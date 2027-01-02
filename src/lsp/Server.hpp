#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>

#ifdef _WIN32
    #include <fcntl.h>
    #include <io.h>
#endif
#include <llvm/Support/Error.h>

#include "AnalysisWorker.hpp"
#include "Workspace.hpp"
#include "protocol.hpp"

namespace AOO::LSP {
    struct Server {
        inline explicit Server(std::filesystem::path executable) : executable(std::move(executable)) {}

        inline int run() {
#ifdef _WIN32
            _setmode(_fileno(stdin), _O_BINARY);
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            std::cin.tie(nullptr);
            std::jthread reader([this] { read(); });
            worker.emplace(executable, log, [this](AnalysisCompletion job) {
                {
                    std::lock_guard lock(mutex);
                    completions.push_back(std::move(job));
                }
                changed.notify_one();
            }, [this](Collection job) {
                {
                    std::lock_guard lock(mutex);
                    collectedInputs.push_back(std::move(job));
                }
                changed.notify_one();
            }, [this](std::shared_ptr<CursorJob> job) {
                {
                    std::lock_guard lock(mutex);
                    cursorCompletions.push_back(std::move(job));
                }
                changed.notify_one();
            }, [this] {
                std::lock_guard lock(mutex);
                return messages.size();
            });
            std::size_t messageBurst = 0;
            for (;;) {
                std::unique_lock lock(mutex);
                const auto cursorReady = [&] {
                    if (cursorCompletions.empty()) return false;
                    if (cursorCompletions.front()->project) return true;
                    return waitingForInputs.empty() && std::ranges::none_of(messages, mayAffectCursor);
                };
                const auto ready = [&] { return closed || !messages.empty() || !completions.empty() || !collectedInputs.empty() || cursorReady(); };
                const auto next = nextDeadline();
                if (next == Clock::time_point::max()) changed.wait(lock, ready);
                else if (!changed.wait_until(lock, next, ready)) {
                    lock.unlock();
                    check();
                    continue;
                }
                const bool worked = !completions.empty() || !collectedInputs.empty() || cursorReady();
                if (messages.empty() || (!closed && messageBurst >= 32 && worked)) {
                    if (closed) break;
                    if (!collectedInputs.empty()) {
                        auto job = std::move(collectedInputs.front());
                        collectedInputs.pop_front();
                        lock.unlock();
                        messageBurst = 0;
                        finishInputs(std::move(job));
                        check(false);
                        continue;
                    }
                    if (cursorReady() && completions.empty()) {
                        auto job = std::move(cursorCompletions.front());
                        cursorCompletions.pop_front();
                        const bool fresh = std::ranges::none_of(messages, [&](const Message& message) {
                            if (mayChangeWorkspace(message)) return true;
                            const auto* object = message.body ? message.body->getAsObject() : nullptr;
                            const auto method = object ? object->getString("method").value_or("") : "";
                            if (job->project) {
                                if (method != "$/cancelRequest") return false;
                                const auto* params = object->getObject("params");
                                const auto* id = params ? params->get("id") : nullptr;
                                if (!id) return false;
                                const auto request = projectRequests.find(describeID(*id));
                                return request != projectRequests.end() && request->second.job == job;
                            }
                            return false;
                        });
                        lock.unlock();
                        messageBurst = 0;
                        if (job->project) finishProject(job, fresh);
                        else finishCursor(std::move(job));
                        check(false);
                        continue;
                    }
                    const bool mayPublish = std::ranges::none_of(messages, mayChangeWorkspace);
                    auto job = std::move(completions.front());
                    completions.pop_front();
                    lock.unlock();
                    messageBurst = 0;
                    finish(std::move(job));
                    check(mayPublish);
                    continue;
                }
                auto incoming = std::move(messages.front());
                messages.pop_front();
                ++messageBurst;
                lock.unlock();
                if (needsInputCollection(incoming)) {
                    if (mayChangeWorkspace(incoming)) {
                        cancelOtherCursors(true);
                        cancelProjects(true);
                    }
                    if (const auto* request = incoming.body ? incoming.body->getAsObject() : nullptr) {
                        const auto method = request->getString("method").value_or("");
                        if (const auto kind = cursorKind(method)) {
                            cancelCursor(cursorSlot(*kind), true);
                            cancelWaitingCursors([&](const auto& queued, const auto&) { return cursorKind(queued) == kind; });
                        }
                    }
                    waitingForInputs.push_back(std::move(incoming));
                    continue;
                }
                auto [message, received, description] = std::move(incoming);
                if (!message) {
                    if (log.enabled(PerformanceLog::Error)) log.write("error", "Could not parse an incoming message");
                    reject(nullptr, -32700, "Parse error");
                    continue;
                }
                auto* request = message->getAsObject();
                if (!request) {
                    if (log.enabled(PerformanceLog::Error)) log.write("error", "Invalid incoming request");
                    reject(nullptr, -32600, "Invalid request");
                    continue;
                }
                const auto* id = request->get("id");
                const auto method = request->getString("method");
                if (id && method == "initialize" && !initialized) {
                    const auto* params = request->getObject("params");
                    configureLog(params ? params->getObject("initializationOptions") : nullptr);
                    if (log.enabled(PerformanceLog::Info))
                        log.write("info", std::format("Server started pid={} executable={}", log.pid(), SourceInputs::utf8(executable)));
                }
                const auto started = description.empty() && !log.enabled(PerformanceLog::Info) ? received : Clock::now();
                if (description.empty() && id && method && log.enabled(PerformanceLog::Info)) {
                    description = describeRequest(*request, *method, *id);
                    log.write("info", "Request received " + description);
                }
                const Timing timing{std::move(description), started, received};
                bool deferred = false;
                try {
                    deferred = handle(*request, id, timing);
                } catch (const std::exception& error) {
                    if (log.enabled(PerformanceLog::Error))
                        log.write("error", "Failed to handle " + method.value_or("message").str());
                    if (id) reject(*id, -32602, json::fixUTF8(error.what()));
                    else showError(error.what());
                }
                if (!deferred) completed(timing);
                // Deadlines remain eligible during a sustained message stream.
                check(false);
            }
            stopAnalysis(false);
            worker.reset();
            if (log.enabled(PerformanceLog::Info)) log.write("info", shutdown ? "Server stopped" : "Server stopped without shutdown");
            return shutdown ? 0 : 1;
        }

    private:
        using Clock = PerformanceLog::Clock;

        std::filesystem::path executable;
        PerformanceLog log;
        struct Key {
            std::size_t configured = 0;
            std::string single;
            auto operator<=>(const Key&) const = default;
        };
        using Job = std::shared_ptr<AnalysisJob>;
        using Collection = std::shared_ptr<CollectInputsJob>;
        struct PathChange {
            Boot::PathIdentity path;
            unsigned kinds = 0;
            bool directory = false;
        };
        struct State {
            std::vector<std::string> documents;
            std::size_t revision = 0, cachedRevision = 0;
            std::optional<Clock::time_point> firstEdit;
            Clock::time_point eligible;
            bool publishPending = false, tokensRefreshed = false;
            std::string reason;
            std::shared_ptr<const Analysis> cached;
            Job job;

            inline bool ready() const { return cached && revision == cachedRevision; }
        };
        struct Timing {
            std::string description;
            Clock::time_point started, received;
        };
        struct Pending {
            json::Value id;
            std::string method, uri;
            json::Object params;
            Timing timing;
            Job job;
            std::optional<json::Object> run;
        };
        struct Published {
            std::optional<std::int64_t> version;
            std::size_t revision;
            auto operator<=>(const Published&) const = default;
        };

        Workspace workspace;
        std::map<std::string, Key> owners;
        std::map<Key, State> active;
        std::map<std::string, Pending> pending;
        std::map<std::string, Published> published;
        std::size_t revision = 0;
        std::optional<AnalysisWorker> worker;
        struct PendingCursor {
            json::Value id;
            Timing timing;
            std::shared_ptr<CursorJob> job;
            json::Object position;
            bool restart = false;
        };
        std::array<std::optional<PendingCursor>, 4> cursorRequests;
        std::map<std::string, PendingCursor> projectRequests;
        std::vector<std::string> completionDocumentation;
        std::string completionDocument;
        std::size_t cursorGeneration = 0;
        bool snippets = false, labelDetails = false;
        bool renameAnnotations = false;
        std::string lastAOO;
        bool publishNeeded = false, refreshNeeded = false, tokensNeeded = false;
        bool semanticRefresh = false, inlayRefresh = false, definitionLinks = false, markdown = false;
        std::size_t refreshID = 0;
        bool initialized = false, shutdown = false;
        std::mutex mutex;
        std::condition_variable changed;
        struct Message {
            std::optional<json::Value> body;
            Clock::time_point received;
            std::string description;
        };
        std::deque<Message> messages;
        std::deque<AnalysisCompletion> completions;
        std::deque<Collection> collectedInputs;
        std::deque<std::shared_ptr<CursorJob>> cursorCompletions;
        Collection collecting;
        std::deque<Message> waitingForInputs;
        bool closed = false;

        static inline bool mayChangeWorkspace(const Message& message) {
            const auto* object = message.body ? message.body->getAsObject() : nullptr;
            if (!object) return false;
            const auto method = object->getString("method").value_or("");
            return method.starts_with("textDocument/did") || method.starts_with("workspace/didChange") ||
                method == "aoo/selectProgram" || method == "shutdown";
        }

        static inline std::optional<CursorQueryKind> cursorKind(llvm::StringRef method) {
            if (method == "textDocument/completion") return CursorQueryKind::Completion;
            if (method == "textDocument/signatureHelp") return CursorQueryKind::Signature;
#ifdef AOO_DEBUG
            if (method == "aoo/cursorTypes") return CursorQueryKind::TypesAtCursor;
#endif
            return {};
        }

        static inline bool mayAffectCursor(const Message& message) {
            if (mayChangeWorkspace(message)) return true;
            const auto* request = message.body ? message.body->getAsObject() : nullptr;
            if (!request) return false;
            const auto method = request->getString("method").value_or("");
            return method == "aoo/cursorMoved" || method == "$/cancelRequest" || cursorKind(method).has_value();
        }

        static inline std::string describeRequest(const json::Object& request, llvm::StringRef method, const json::Value& id) {
            auto description = std::format("{} id={}", method.str(), describeID(id));
            if (const auto* params = request.getObject("params")) {
                const auto* document = params->getObject("textDocument");
                if (const auto uri = (document ? document : params)->getString("uri"))
                    description += " file=" + uri->str();
            }
            return description;
        }

        static inline std::string describeID(const json::Value& id) {
            return id.getAsInteger() || id.getAsString() ? llvm::formatv("{0}", id).str() : "null";
        }

        inline void read() {
            while (auto body = readMessage()) {
                const bool info = log.enabled(PerformanceLog::Info);
                const bool verbose = log.enabled(PerformanceLog::Verbose);
                auto received = info ? Clock::now() : Clock::time_point{};
                std::optional<json::Value> message;
                std::string description, queued;
                if (auto value = json::parse(*body)) {
                    const auto* object = value->getAsObject();
                    const auto method = object ? object->getString("method") : std::nullopt;
                    if (method == "exit") break;
                    if (method == "initialize" && received == Clock::time_point{}) received = Clock::now();
                    if (info && method) {
                        if (const auto* id = object->get("id")) {
                            description = describeRequest(*object, *method, *id);
                            log.write("info", "Request received " + description);
                        }
                    }
                    if (verbose) {
                        queued = method.value_or("response").str();
                        if (method == "$/cancelRequest")
                            if (const auto* params = object->getObject("params"))
                                if (const auto* id = params->get("id"))
                                    queued += " id=" + describeID(*id);
                    }
                    message.emplace(std::move(*value));
                }
                else llvm::consumeError(value.takeError());
                std::size_t pending;
                {
                    std::lock_guard lock(mutex);
                    messages.push_back({std::move(message), received, std::move(description)});
                    pending = messages.size();
                }
                changed.notify_one();
                if (verbose) log.write("verbose", std::format("Queued {} pending={}", queued.empty() ? "invalid message" : queued, pending));
            }
            {
                std::lock_guard lock(mutex);
                closed = true;
            }
            changed.notify_one();
        }

        inline void configureLog(const json::Object* settings) {
            if (!settings) return;
            if (const auto* inner = settings->getObject("aoo")) settings = inner;
            if (const auto level = settings->getString("logLevel")) log.configure(std::string_view(*level));
        }

        inline void completed(const Timing& timing) {
            if (timing.description.empty() || !log.enabled(PerformanceLog::Info)) return;
            const auto elapsed = Clock::now() - timing.started;
            const auto queued = timing.received == Clock::time_point{} ? Clock::duration::zero() : timing.started - timing.received;
            log.write("info", std::format("Request completed {} total={} ms queued={} ms handling={} ms",
                timing.description, log.milliseconds(queued + elapsed), log.milliseconds(queued), log.milliseconds(elapsed)));
        }

        inline std::shared_ptr<const Program> configured(const Key& key) const {
            const auto it = std::ranges::find(workspace.programs, key.configured, [](const auto& program) { return program->id; });
            return it == workspace.programs.end() ? nullptr : *it;
        }

        inline bool pendingMembership(const std::string& uri) const {
            if (!collecting) return false;
            const auto doc = workspace.documents.find(uri);
            if (doc == workspace.documents.end() || !doc->second.identity) return false;
            const auto& identity = *doc->second.identity;
            return std::ranges::any_of(collecting->programs, [&](const auto& program) {
                return !program->input || program->input->watched.affected(identity);
            });
        }

        inline bool needsInputCollection(const Message& message) const {
            if (shutdown || !collecting || !message.body) return false;
            const auto* object = message.body->getAsObject();
            if (!object) return false;
            const auto method = object->getString("method").value_or("");
            if (method == "aoo/cursorMoved") return !waitingForInputs.empty();
            if (method == "workspace/didChangeWatchedFiles") {
                // Collect the union of independent watcher bursts. An earlier
                // lifecycle change still has to be applied before later events.
                return std::ranges::any_of(waitingForInputs, mayChangeWorkspace);
            }
            if (method == "textDocument/didChange") return !waitingForInputs.empty();
            if (method.starts_with("textDocument/did") || method == "workspace/didChangeConfiguration" ||
                method == "aoo/selectProgram") return true;
            if (object->get("id") && projectMethod(method)) return true;
            if (!object->get("id") || (method != "aoo/programs" && !method.starts_with("textDocument/"))) return false;
            const auto* params = object->getObject("params");
            const auto* document = params ? params->getObject("textDocument") : nullptr;
            if (!document) document = params;
            if (!document) return false;
            const auto uri = document->getString("uri").value_or("").str();
            if (method == "textDocument/references")
                if (const auto path = filePath(uri); path && llvm::StringRef(SourceInputs::utf8(path->extension())).equals_insensitive(".h"))
                    return true;
            if (pendingMembership(uri)) return true;
            const auto owner = owners.find(uri);
            const auto* state = owner == owners.end() ? nullptr : &active.at(owner->second);
            if (std::ranges::any_of(waitingForInputs, [&](const Message& ahead) {
                if (!mayChangeWorkspace(ahead)) return false;
                const auto& earlier = *ahead.body->getAsObject();
                const auto kind = earlier.getString("method").value_or("");
                const auto* args = earlier.getObject("params");
                const auto* earlierDoc = args ? args->getObject("textDocument") : nullptr;
                if (!earlierDoc) return true;
                const auto earlierURI = earlierDoc->getString("uri").value_or("").str();
                if (earlierURI == uri || !state || !state->ready()) return true;
                if (auto doc = workspace.documents.find(earlierURI); doc != workspace.documents.end())
                    return doc->second.identity && state->cached->inputs.affected(*doc->second.identity);
                if (kind == "textDocument/didOpen")
                    if (const auto path = filePath(earlierURI)) return state->cached->inputs.affected(Boot::PathIdentity(*path));
                return false;
            })) return true;
            return state && blocked(*state);
        }

        inline bool blocked(const State& state) const {
            return collecting && std::ranges::any_of(state.documents, [&](const auto& uri) {
                return !workspace.documents.contains(uri) || pendingMembership(uri);
            });
        }

        inline void refreshProgramInputs(const std::vector<PathChange>& paths, bool configure = false) {
            std::vector<std::shared_ptr<const Program>> programs;
            for (const auto& program : workspace.programs) {
                const bool affected = !program->input ? configure : std::ranges::any_of(paths, [&](const auto& change) {
                    return change.kinds && program->input->watched.affected(change.path, change.directory) &&
                        (change.kinds != (1u << 2) || !program->input->unchangedFile(change.path));
                });
                if (affected) programs.push_back(program);
            }
            if (programs.empty()) return;
            if (collecting) {
                collecting->wanted = false;
                for (const auto& previous : collecting->programs)
                    if (!std::ranges::contains(programs, previous)) programs.push_back(previous);
            }
            collecting = std::shared_ptr<CollectInputsJob>(new CollectInputsJob{workspace.root, workspace.inputs(), std::move(programs)});
            worker->submit(collecting);
        }

        inline void finishInputs(Collection job) {
            if (job != collecting || !job->wanted || shutdown) return;
            for (const auto& program : job->collected) {
                const auto at = std::ranges::find(workspace.programs, program->id, [](const auto& item) { return item->id; });
                if (at != workspace.programs.end()) *at = program;
            }
            collecting.reset();
            reconcile("program inputs collected", {});
            publishNeeded = true;
            for (const auto& error : job->errors) showError("AOO could not collect program inputs. " + error);
            {
                std::lock_guard lock(mutex);
                while (!waitingForInputs.empty()) {
                    messages.push_front(std::move(waitingForInputs.back()));
                    waitingForInputs.pop_back();
                }
            }
        }

        inline void retire(State& state) {
            if (!state.job) return;
            state.job->current = false;
            if (state.job->available) deliverWaiters(state.job, false);
            releaseObsolete(state.job);
            state.job.reset();
        }

        inline void releaseObsolete(const Job& job) {
            if (!job->current && job->waiters.empty()) job->wanted = false;
        }

        inline void invalidate(State& state, llvm::StringRef reason) {
            retire(state);
            state.revision = ++revision;
            state.publishPending = false;
            state.reason = reason.str();
            const auto now = Clock::now();
            using namespace std::chrono_literals;
            if (reason == "textDocument/didChange" || reason == "workspace/didChangeWatchedFiles" || reason == "textDocument/didSave") {
                if (!state.firstEdit) state.firstEdit = now;
                state.eligible = std::min(now + 150ms, *state.firstEdit + 500ms);
            } else {
                state.firstEdit.reset();
                state.eligible = now + 150ms;
            }
            if (log.enabled(PerformanceLog::Verbose))
                log.write("verbose", "Snapshot invalidated by " + state.reason + " file=" + state.documents.front());
        }

        inline void reconcile(llvm::StringRef reason, const std::vector<PathChange>& paths,
            const std::string& changedURI = {}, bool continuingCompletion = false) {
            cancelOtherCursors(true);
            cancelProjects(true);
            auto& completion = cursorSlot(CursorQueryKind::Completion);
            if (reason == "textDocument/didClose") {
                if (completion && completion->job->uri == changedURI) cancelCursor(completion, true);
                if (completionDocument == changedURI) completionDocumentation.clear();
            }
            if (completion && !continuingCompletion) {
                completion->job->wanted = false;
                completion->restart = true;
            }
            refreshProgramInputs(paths, reason == "workspace/didChangeConfiguration");
            std::set<Key> changedOwners;
            if (!collecting && reason != "textDocument/didChange" && reason != "textDocument/didSave") {
                owners.clear();
                std::map<Key, std::vector<std::string>> groups;
                for (const auto& [uri, doc] : workspace.documents) {
                    if (doc.path.extension() == ".h") continue;
                    const auto* program = workspace.selected(doc);
                    Key key = program ? Key{program->id, {}} : Key{0, uri};
                    owners.emplace(uri, key);
                    groups[std::move(key)].push_back(uri);
                }
                for (auto it = active.begin(); it != active.end();) {
                    if (groups.contains(it->first)) ++it;
                    else {
                        retire(it->second);
                        it = active.erase(it);
                        publishNeeded = true;
                    }
                }
                for (auto& [key, documents] : groups) {
                    auto& state = active[key];
                    if (state.documents == documents) continue;
                    state.documents = std::move(documents);
                    changedOwners.insert(key);
                }
            }

            bool affected = false;
            for (auto& [key, state] : active) {
                const auto program = configured(key);
                const bool direct = !changedURI.empty() && std::ranges::binary_search(state.documents, changedURI);
                const bool depends = std::ranges::any_of(paths, [&](const auto& change) {
                    const auto& path = change.path;
                    if (state.cached && state.cached->inputs.affected(path, change.directory)) return true;
                    if (program && program->input && program->input->watched.affected(path, change.directory)) return true;
                    if (!key.configured) {
                        const auto doc = workspace.documents.find(key.single);
                        if (doc != workspace.documents.end() && doc->second.identity && doc->second.identity->sameFile(path))
                            return true;
                    }
                    if (state.ready()) return false;
                    // Before the new search finishes its header dependencies may differ.
                    // Do not keep a job that may have captured an older header overlay.
                    const Boot::PathLess less;
                    const auto ext = path.absolute.extension();
                    const bool source = !less(ext, ".aoo") && !less(".aoo", ext);
                    if (!source && (!program || !program->options.noStd || (program->input && !program->input->paths.headers.empty()))) return true;
                    if (program && program->options.noStd) return false;
                    const auto shipped = executable.parent_path().parent_path() / "lib/aoo/std";
                    const auto checkout = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "std";
                    for (auto dir = path.canonical; dir.has_relative_path(); dir = dir.parent_path())
                        if ((!less(dir, shipped) && !less(shipped, dir)) ||
                            (!less(dir, checkout) && !less(checkout, dir))) return true;
                    return false;
                });
                if (!direct && !depends && !changedOwners.contains(key)) continue;
                invalidate(state, reason);
                affected = true;
            }
            if (reason == "workspace/didChangeWatchedFiles" && !affected && log.enabled(PerformanceLog::Verbose))
                log.write("verbose", "Ignored workspace/didChangeWatchedFiles: no affected snapshot");
            if (reason == "textDocument/didOpen" || reason == "textDocument/didClose") publishNeeded = true;
            if (completion && completion->restart && !collecting) restartCompletion(completion);
        }

        inline Job start(const Key& key, State& state, llvm::StringRef trigger, int priority) {
            if (state.job) {
                worker->promote(state.job, priority);
                return state.job;
            }
            const auto program = configured(key);
            const auto& primary = workspace.documents.at(state.documents.front());
            state.job = std::shared_ptr<AnalysisJob>(new AnalysisJob{
                program ? program : Program::single(primary), workspace.inputs(), state.documents,
                state.revision, trigger.str(), state.reason, markdown
            });
            return state.job;
        }

        inline Clock::time_point nextDeadline() const {
            if (shutdown) return Clock::time_point::max();
            auto next = Clock::time_point::max();
            if (publishNeeded) return Clock::now();
            for (const auto& [key, state] : active)
                if (!blocked(state) && !state.job && (!state.ready() || state.publishPending)) next = std::min(next, state.eligible);
            return next;
        }

        inline void check(bool publishNow = true) {
            if (shutdown) return;
            const auto now = Clock::now();
            for (auto& [key, state] : active) {
                if (state.eligible > now || blocked(state)) continue;
                if (state.ready()) {
                    state.firstEdit.reset();
                    if (state.publishPending) {
                        state.publishPending = false;
                        publishNeeded = true;
                        refreshNeeded |= !state.cached->navigation->empty();
                        tokensNeeded |= !state.tokensRefreshed && !state.cached->navigation->empty();
                    }
                } else {
                    state.firstEdit.reset();
                    if (!state.job) {
                        auto job = start(key, state, "diagnostics", 2);
                        worker->submit(job, 2);
                    }
                }
            }
            if (publishNow && publishNeeded) publishCurrent();
        }

        inline void publishCurrent() {
            publishNeeded = false;
            struct Update {
                const DocumentDiagnostics* diagnostics;
                std::size_t revision;
            };
            std::map<std::string, Update> updates;
            bool unsettled = bool(collecting);
            auto collect = [&](const Key& key, const State& state) {
                const bool ready = !blocked(state) && state.ready() && state.eligible <= Clock::now();
                unsettled |= !ready;
                if (!ready) return;
                for (const auto& [uri, diagnostics] : state.cached->diagnostics) {
                    const auto owner = owners.find(uri);
                    if (owner != owners.end() && owner->second != key) continue;
                    updates.try_emplace(uri, Update{&diagnostics, state.revision});
                }
            };
            for (const auto& program : workspace.programs) {
                const Key key{program->id, {}};
                if (auto it = active.find(key); it != active.end()) collect(key, it->second);
            }
            for (const auto& [key, state] : active)
                if (!key.configured) collect(key, state);
            for (const auto& [uri, doc] : workspace.documents) {
                if (auto owner = owners.find(uri); owner != owners.end()) {
                    const auto& state = active.at(owner->second);
                    if (!blocked(state) && state.ready() && state.eligible <= Clock::now()) updates.try_emplace(uri, Update{nullptr, state.revision});
                } else if (!unsettled) {
                    std::size_t related = 0;
                    if (doc.identity)
                        for (const auto& [key, state] : active)
                            if (state.cached->inputs.affected(*doc.identity)) related = std::max(related, state.revision);
                    updates.try_emplace(uri, Update{nullptr, related});
                }
            }
            for (const auto& [uri, previous] : published)
                if (!unsettled || (previous.version && !workspace.documents.contains(uri)))
                    updates.try_emplace(uri, Update{nullptr, revision});

            for (const auto& [uri, update] : updates) {
                const auto doc = workspace.documents.find(uri);
                const auto owner = owners.find(uri);
                const bool open = doc != workspace.documents.end();
                const Published stamp{open ? std::optional{doc->second.version} : std::nullopt, update.revision};
                const auto previous = published.find(uri);
                if (owner == owners.end() && unsettled &&
                    (open || previous == published.end() || !previous->second.version)) continue;
                if (previous != published.end() && previous->second == stamp) continue;
                json::Array items = update.diagnostics ? update.diagnostics->items : json::Array{};
                if (open || !items.empty()) published.insert_or_assign(uri, stamp);
                else if (previous != published.end()) published.erase(previous);
                else continue;
                json::Object params{{"uri", uri}, {"diagnostics", std::move(items)}};
                if (open) params["version"] = doc->second.version;
                notify("textDocument/publishDiagnostics", std::move(params));
            }
            if (refreshNeeded) {
                refreshNeeded = false;
                if (semanticRefresh && tokensNeeded) refreshTokens();
                tokensNeeded = false;
                if (inlayRefresh) send(json::Object{{"id", ++refreshID}, {"method", "workspace/inlayHint/refresh"}});
            }
        }

        inline json::Value answer(const Analysis& analysis, const std::string& uri, llvm::StringRef method,
            const json::Object& params) const {
            if (const auto file = analysis.navigation->find(uri); file != analysis.navigation->end()) {
                if (method == "textDocument/inlayHint")
                    return file->second.inlayHints(params.getObject("range"), analysis.hints.at(uri));
                if (method != "textDocument/references") {
                    const auto cleanup = analysis.cleanupHovers.find(uri);
                    return file->second.query(method, params, definitionLinks, cleanup == analysis.cleanupHovers.end() ? nullptr : &cleanup->second);
                }
                const auto* site = file->second.referenceSite(params.getObject("position"));
                if (!site) return json::Array{};
                const auto* context = params.getObject("context");
                const bool includeDeclaration = context && context->getBoolean("includeDeclaration").value_or(false);
                std::set<Frontend::SourceRange> seen;
                json::Array matches;
                for (auto target : site->targets) {
                    const auto it = analysis.references.find(target);
                    if (it == analysis.references.end()) continue;
                    for (const auto& [at, location] : it->second) {
                        if ((!includeDeclaration && at == target) || !seen.insert(at).second) continue;
                        matches.push_back(json::Object{{"uri", location.uri}, {"range", json::Object(location.range)}});
                    }
                }
                return matches;
            }
            if (method == "textDocument/documentHighlight") return json::Array{};
            return nullptr;
        }

        inline json::Object runInfo(json::Object result, const Program& program, const Analysis& analysis) const {
            json::Array files;
            for (const auto& uri : analysis.runFiles) files.push_back(uri);
            result["files"] = std::move(files);
            result["arguments"] = program.options.runArguments();
            return result;
        }

        inline bool query(const json::Value& id, llvm::StringRef method, const json::Object& params,
            const Timing& timing, const std::string& uri, std::optional<json::Object> run = {}) {
            const auto owner = owners.find(uri);
            if (owner == owners.end()) {
                reply(id, nullptr);
                return false;
            }
            lastAOO = uri;
            auto& state = active.at(owner->second);
            if (state.ready()) {
                if (log.enabled(PerformanceLog::Verbose)) log.write("verbose", "Snapshot reused for " + method.str());
                if (run) {
                    auto program = configured(owner->second);
                    if (!program) program = Program::single(workspace.documents.at(uri));
                    reply(id, runInfo(std::move(*run), *program, *state.cached));
                } else reply(id, answer(*state.cached, uri, method, params));
                return false;
            }
            const auto idKey = describeID(id);
            if (pending.contains(idKey)) {
                reject(id, -32600, "Duplicate request ID");
                return false;
            }
            const int priority = method == "textDocument/hover" || method == "textDocument/definition" || run ? 0 : 1;
            const bool fresh = !state.job;
            const auto job = start(owner->second, state, method, priority);
            if (!run && job->available && matches(job, state) && deliver(*job, id, method, params, uri)) return false;
            pending.emplace(idKey, Pending{id, method.str(), uri, params, timing, job, std::move(run)});
            job->waiters.insert(idKey);
            if (fresh) worker->submit(job, priority);
            return true;
        }

        inline void refreshTokens() {
            send(json::Object{{"id", ++refreshID}, {"method", "workspace/semanticTokens/refresh"}});
        }

        inline bool matches(const Job& job, const State& state) const {
            if (!job->current || state.job != job || state.revision != job->revision || blocked(state)) return false;
            return std::ranges::all_of(job->documents, [&](const auto& uri) {
                const auto it = workspace.documents.find(uri);
                const auto& input = job->inputs->documents.at(uri);
                return it != workspace.documents.end() && it->second.version == input.version && it->second.text == input.text;
            });
        }

        inline bool deliver(AnalysisJob& job, const json::Value& id, llvm::StringRef method,
            const json::Object& params, const std::string& uri, bool current = true) {
            const auto file = job.available->find(uri);
            if (file == job.available->end()) return false;
            const auto& nav = file->second;
            const bool names = job.stage == Boot::Stage::Names;
            if (method == "textDocument/semanticTokens/full") {
                // Names are useful on first open, but would erase view and
                // modification modifiers the editor already tracks across edits.
                if (!current || !semanticRefresh || (names && (nav.highlights.empty() || workspace.documents.at(uri).hasTypedNavigation)))
                    return false;
                if (names) job.partialTokens = true;
            } else if (method == "textDocument/definition" || method == "textDocument/documentHighlight") {
                if (names && !nav.ordinary(params)) return false;
            } else if (method != "textDocument/foldingRange" && !(method == "textDocument/hover" && !names && !nav.cleanupQuery(params))) return false;
            reply(id, nav.query(method, params, definitionLinks));
            if (log.enabled(PerformanceLog::Info))
                log.write("info", std::format("Delivered id={} stage={} analysis={}", describeID(id), names ? "names" : "types", job.analysisID));
            return true;
        }

        inline std::size_t deliverWaiters(const Job& job, bool current) {
            return std::erase_if(job->waiters, [&](const auto& id) {
                auto it = pending.find(id);
                if (it == pending.end() || it->second.job != job) return true;
                auto& request = it->second;
                try {
                    if (request.run || !deliver(*job, request.id, request.method, request.params, request.uri, current)) return false;
                } catch (const std::exception& error) {
                    reject(request.id, -32603, json::fixUTF8(error.what()));
                }
                completed(request.timing);
                pending.erase(it);
                return true;
            });
        }

        inline void publication(const AnalysisCompletion& update, const NavigationMap& files, std::size_t answered) {
            if (!log.enabled(PerformanceLog::Info)) return;
            const auto stage = update.stage == Boot::Stage::Names ? "names" : update.stage == Boot::Stage::Types ? "types" : "final";
            std::size_t items = 0;
            for (const auto& [uri, nav] : files)
                items += nav.items.size() + nav.highlights.size() + nav.folds.size() + nav.hovers.size() + nav.symbolSites.size();
            if (update.stage == Boot::Stage::MIR) {
                const auto& analysis = *update.job->result;
                for (const auto& [uri, list] : analysis.hints) items += list.size();
                for (const auto& [uri, doc] : analysis.diagnostics) items += doc.items.size();
                for (const auto& [target, refs] : analysis.references) items += refs.size();
            }
            log.write("info", std::format("Analysis #{} published stage={} elapsed={} ms items={} answered={}",
                update.id, stage, log.milliseconds(Clock::now() - update.started), items, answered));
        }

        inline void finish(AnalysisCompletion update) {
            const auto& job = update.job;
            if (shutdown || !job->wanted) return;
            if (update.navigation) {
                job->available = std::move(update.navigation);
                job->stage = update.stage;
                job->analysisID = update.id;
                const auto owner = owners.find(job->documents.front());
                const auto state = owner == owners.end() ? active.end() : active.find(owner->second);
                const bool current = state != active.end() && matches(job, state->second);
                if (current && job->stage == Boot::Stage::Types)
                    for (const auto& [uri, nav] : *job->available) workspace.documents.at(uri).hasTypedNavigation = true;
                const auto answered = current || !job->current ? deliverWaiters(job, current) : 0;
                releaseObsolete(job);
                publication(update, *job->available, answered);
                if (current && job->partialTokens && job->stage == Boot::Stage::Types) refreshTokens();
                return;
            }
            if (!job->result) return;
            for (const auto& id : job->waiters) {
                const auto it = pending.find(id);
                if (it == pending.end() || it->second.job != job) continue;
                auto entry = pending.extract(id);
                auto& request = entry.mapped();
                try {
                    if (request.run) reply(request.id, runInfo(std::move(*request.run), *job->program, *job->result));
                    else reply(request.id, answer(*job->result, request.uri, request.method, request.params));
                } catch (const std::exception& error) {
                    reject(request.id, -32603, json::fixUTF8(error.what()));
                }
                if (log.enabled(PerformanceLog::Info)) log.write("info", std::format("Delivered id={} stage=final analysis={}", id, update.id));
                completed(request.timing);
            }
            publication(update, *job->result->navigation, job->waiters.size());
            for (auto& [key, state] : active) {
                if (state.job != job) continue;
                if (!job->result->error.empty()) {
                    if (log.enabled(PerformanceLog::Error)) log.write("error", "Program analysis failed for " + job->documents.front());
                    showError(job->result->error);
                }
                state.cached = std::make_shared<Analysis>(std::move(*job->result));
                state.tokensRefreshed = job->partialTokens && job->stage == Boot::Stage::Types;
                state.cachedRevision = job->revision;
                state.job.reset();
                // A request already paid for this revision's analysis. A
                // client may have coalesced its document changes before sending it.
                state.eligible = Clock::now();
                state.publishPending = true;
                break;
            }
        }

        inline void cancel(const json::Value& id) {
            const auto key = describeID(id);
            if (auto slot = std::ranges::find_if(cursorRequests, [&](const auto& request) {
                return request && describeID(request->id) == key;
            }); slot != cursorRequests.end()) {
                cancelCursor(*slot, true);
                return;
            }
            if (auto project = projectRequests.extract(key); !project.empty()) {
                cancelProject(project.mapped(), true);
                return;
            }
            const auto waiting = std::ranges::find_if(waitingForInputs, [&](const Message& message) {
                const auto* request = message.body ? message.body->getAsObject() : nullptr;
                const auto* requestID = request ? request->get("id") : nullptr;
                return requestID && describeID(*requestID) == key;
            });
            if (waiting != waitingForInputs.end()) {
                waitingForInputs.erase(waiting);
                reject(id, -32800, "Request cancelled");
                return;
            }
            auto entry = pending.extract(key);
            if (entry.empty()) return;
            auto& request = entry.mapped();
            auto& job = request.job;
            job->waiters.erase(key);
            releaseObsolete(job);
            reject(request.id, -32800, "Request cancelled");
            if (log.enabled(PerformanceLog::Verbose)) log.write("verbose", "Cancelled request id=" + key);
            completed(request.timing);
        }

        inline void stopAnalysis(bool respond) {
            for (auto& slot : cursorRequests) cancelCursor(slot, respond);
            cancelProjects(respond);
            completionDocumentation.clear();
            if (collecting) collecting->wanted = false;
            if (respond) for (const auto& message : waitingForInputs)
                if (const auto* request = message.body->getAsObject())
                    if (const auto* id = request->get("id")) reject(*id, -32800, "Server is shutting down");
            waitingForInputs.clear();
            for (const auto& [id, request] : pending) {
                request.job->wanted = false;
                if (respond) reject(request.id, -32800, "Server is shutting down");
            }
            pending.clear();
            for (auto& [key, state] : active)
                if (state.job) state.job->wanted = false;
        }

        inline std::optional<PendingCursor>& cursorSlot(CursorQueryKind kind) { return cursorRequests[static_cast<std::size_t>(kind)]; }

        inline bool hasCursor(const std::string& key) const {
            return std::ranges::any_of(cursorRequests, [&](const auto& request) { return request && describeID(request->id) == key; });
        }

        inline void cancelCursor(std::optional<PendingCursor>& slot, bool respond) {
            if (!slot) return;
            slot->job->wanted = false;
            if (respond) {
                reject(slot->id, -32800, "Request cancelled");
                completed(slot->timing);
            }
            slot.reset();
        }

        inline void cancelOtherCursors(bool respond) {
            for (auto& slot : cursorRequests) if (slot && slot->job->kind != CursorQueryKind::Completion) cancelCursor(slot, respond);
        }

        static inline bool samePosition(const json::Object& left, const json::Object& right) {
            return left.getInteger("line") == right.getInteger("line") && left.getInteger("character") == right.getInteger("character");
        }

        static inline bool identifierCharacters(std::string_view text) {
            for (std::size_t i = 0; i < text.size();) {
                const auto scalar = Frontend::decodeUTF8(text, i);
                if (!u_hasBinaryProperty(scalar.value, UCHAR_XID_CONTINUE)) return false;
                i += scalar.width;
            }
            return !text.empty();
        }

        inline bool completionEdit(const std::string& before, const std::string& after, const json::Array* changes) {
            auto& slot = cursorSlot(CursorQueryKind::Completion);
            if (before == after) return true;
            const Frontend::SourceFile old(0, {}, before), updated(0, {}, after);
            const auto cursor = byteOffset(old, &slot->position);
            if (!cursor || !samePosition(position(old, *cursor), slot->position)) {
                cancelCursor(slot, true);
                return false;
            }
            std::size_t begin = 0, end = 0, inserted = 0;
            const auto* edit = changes && changes->size() == 1 ? changes->front().getAsObject() : nullptr;
            const auto* range = edit ? edit->getObject("range") : nullptr;
            if (range) {
                begin = *byteOffset(old, range->getObject("start"));
                end = *byteOffset(old, range->getObject("end"));
                inserted = edit->getString("text")->size();
            } else if (after.size() > before.size() && after.starts_with(std::string_view(before).substr(0, *cursor))
                && after.ends_with(std::string_view(before).substr(*cursor))) {
                begin = end = *cursor;
                inserted = after.size() - before.size();
            } else {
                while (begin < before.size() && begin < after.size() && before[begin] == after[begin]) ++begin;
                end = before.size();
                auto newEnd = after.size();
                while (end > begin && newEnd > begin && before[end - 1] == after[newEnd - 1]) { --end; --newEnd; }
                inserted = newEnd - begin;
            }
            if (begin == *cursor && end == begin && identifierCharacters(std::string_view(after).substr(begin, inserted))) {
                slot->position = position(updated, *cursor + inserted);
                return true;
            }
            if (begin <= *cursor && *cursor <= end) cancelCursor(slot, true);
            else if (end < *cursor) slot->position = position(updated, *cursor - (end - begin) + inserted);
            return false;
        }

        inline void restartCompletion(std::optional<PendingCursor>& slot) {
            const auto& old = *slot->job;
            const auto document = workspace.documents.find(old.uri);
            const auto owner = owners.find(old.uri);
            if (document == workspace.documents.end() || owner == owners.end()) {
                cancelCursor(slot, true);
                return;
            }
            const Frontend::SourceFile source(0, {}, *document->second.text);
            const auto byte = byteOffset(source, &slot->position);
            if (!byte || !samePosition(position(source, *byte), slot->position)) {
                cancelCursor(slot, true);
                return;
            }
            auto program = configured(owner->second);
            if (!program) program = Program::single(document->second);
            auto job = std::shared_ptr<CursorJob>(new CursorJob{
                std::move(program), workspace.inputs(), old.uri, slot->position, old.kind, old.snippets, old.markdown, old.labelDetails, old.trigger
            });
            slot->job = job;
            slot->restart = false;
            worker->submit(std::move(job));
        }

        inline void cancelProject(const PendingCursor& request, bool respond) {
            request.job->wanted = false;
            if (respond) {
                reject(request.id, -32800, "Request cancelled");
                completed(request.timing);
            }
        }

        inline void cancelProjects(bool respond) {
            for (const auto& [key, request] : projectRequests) cancelProject(request, respond);
            projectRequests.clear();
        }

        inline void cancelWaitingCursors(llvm::function_ref<bool(llvm::StringRef, const json::Object&)> cancels) {
            std::erase_if(waitingForInputs, [&](const Message& message) {
                const auto* request = message.body ? message.body->getAsObject() : nullptr;
                if (!request) return false;
                const auto method = request->getString("method").value_or("");
                if (!cursorKind(method)) return false;
                const auto* id = request->get("id");
                const auto* params = request->getObject("params");
                if (!id || !params || !cancels(method, *params)) return false;
                reject(*id, -32800, "Request cancelled");
                return true;
            });
        }

        inline bool requestCursor(const json::Value& id, llvm::StringRef method, const json::Object& params, const Timing& timing) {
            const auto* textDocument = params.getObject("textDocument");
            const auto uri = textDocument ? textDocument->getString("uri").value_or("").str() : "";
            const auto document = workspace.documents.find(uri);
            const auto owner = owners.find(uri);
            const auto* position = params.getObject("position");
            if (!position || owner == owners.end() || document == workspace.documents.end() || !document->second.isAOO) {
                reply(id, nullptr);
                return false;
            }
            lastAOO = uri;
            const auto key = describeID(id);
            if (pending.contains(key) || projectRequests.contains(key) || hasCursor(key)) {
                reject(id, -32600, "Duplicate request ID");
                return false;
            }
            auto kind = *cursorKind(method);
#ifdef AOO_DEBUG
            if (method == "aoo/cursorTypes") kind = params.getBoolean("full").value_or(false) ? CursorQueryKind::AllTypes : CursorQueryKind::TypesAtCursor;
#endif
            auto& slot = cursorSlot(kind);
            cancelCursor(slot, true);
            std::string trigger;
            if (kind == CursorQueryKind::Completion) {
                if (const auto* context = params.getObject("context")) trigger = context->getString("triggerCharacter").value_or("").str();
                if (trigger == ">") {
                    Frontend::SourceFile text(0, {}, *document->second.text);
                    const auto at = byteOffset(text, position);
                    if (!at || *at < 2 || text.bytes().substr(*at - 2, 2) != "->") {
                        ++cursorGeneration;
                        completionDocument = uri;
                        completionDocumentation.clear();
                        reply(id, json::Object{{"isIncomplete", false}, {"items", json::Array{}}});
                        return false;
                    }
                }
            }
            auto program = configured(owner->second);
            if (!program) program = Program::single(document->second);
            auto job = std::shared_ptr<CursorJob>(new CursorJob{
                std::move(program), workspace.inputs(), uri, *position, kind, snippets, markdown, labelDetails, std::move(trigger)
            });
            slot.emplace(PendingCursor{id, timing, job, *position});
            worker->submit(std::move(job));
            return true;
        }

        inline bool requestProject(const json::Value& id, llvm::StringRef method, const json::Object& params, const Timing& timing) {
            const auto* item = params.getObject("textDocument");
            std::string uri = item ? item->getString("uri").value_or("").str() : lastAOO;
            auto open = workspace.documents.find(uri);
            if (method == "workspace/symbol" && (open == workspace.documents.end() || !open->second.isAOO)) {
                open = std::ranges::find_if(workspace.documents, [](const auto& entry) { return entry.second.isAOO; });
                uri = open == workspace.documents.end() ? "" : open->first;
            }
            if (method != "workspace/symbol" && (open == workspace.documents.end() ||
                (method != "textDocument/references" && !open->second.isAOO))) {
                reply(id, nullptr);
                return false;
            }
            const auto key = describeID(id);
            if (pending.contains(key) || projectRequests.contains(key) || hasCursor(key)) {
                reject(id, -32600, "Duplicate request ID");
                return false;
            }
            ProjectRequest request{method.str(), params, {}, workspace.folders, renameAnnotations};
            if (open != workspace.documents.end() && open->second.isAOO) {
                lastAOO = uri;
                const auto owner = owners.find(uri);
                auto program = owner == owners.end() ? nullptr : configured(owner->second);
                request.programs.push_back(program ? std::move(program) : Program::single(open->second));
            } else if (method == "workspace/symbol" && !workspace.programs.empty()) request.programs.push_back(workspace.programs.front());
            if (method == "textDocument/prepareRename" || method == "textDocument/rename" || method == "textDocument/references") {
                for (const auto& program : workspace.programs)
                    if (program->input && !std::ranges::contains(request.programs, program)) request.programs.push_back(program);
                if (method == "textDocument/references") for (const auto& [owner, state] : active)
                    if (!owner.configured && workspace.documents.contains(owner.single))
                        request.programs.push_back(Program::single(workspace.documents.at(owner.single)));
            }
            if (request.programs.empty()) {
                reply(id, json::Array{});
                return false;
            }
            auto job = std::shared_ptr<CursorJob>(new CursorJob{request.programs.front(), workspace.inputs(), uri, {},
                CursorQueryKind::Signature, false, markdown});
            job->project.emplace(std::move(request));
            projectRequests.emplace(key, PendingCursor{id, timing, job});
            worker->submit(std::move(job));
            return true;
        }

        inline void finishCursor(std::shared_ptr<CursorJob> job) {
            auto& slot = cursorSlot(job->kind);
            if (!slot || slot->job != job || slot->restart) return;
            auto& result = job->result;
            if (job->kind == CursorQueryKind::Completion) {
                ++cursorGeneration;
                completionDocument = job->uri;
                completionDocumentation = std::move(result.documentation);
                if (auto* object = result.value.getAsObject())
                    if (auto* items = object->getArray("items")) for (auto& value : *items)
                        if (auto* item = value.getAsObject())
                            if (auto* data = item->getObject("data")) (*data)["generation"] = cursorGeneration;
            }
            reply(slot->id, std::move(result.value));
            completed(slot->timing);
            slot.reset();
        }

        inline void finishProject(const std::shared_ptr<CursorJob>& job, bool fresh) {
            const auto found = std::ranges::find_if(projectRequests, [&](const auto& entry) { return entry.second.job == job; });
            if (found == projectRequests.end()) return;
            const auto& request = found->second;
            if (!fresh) cancelProject(request, true);
            else {
                if (!job->projectError.empty()) reject(request.id, -32803, job->projectError);
                else reply(request.id, std::move(job->result.value));
                completed(request.timing);
            }
            projectRequests.erase(found);
        }

        inline void resolveCompletion(const json::Value& id, json::Object item) const {
            if (const auto* data = item.getObject("data")) {
                const auto generation = data->getInteger("generation");
                const auto index = data->getInteger("index");
                if (generation == static_cast<std::int64_t>(cursorGeneration) && index && *index >= 0
                    && static_cast<std::size_t>(*index) < completionDocumentation.size())
                    item["documentation"] = json::Object{{"kind", markdown ? "markdown" : "plaintext"},
                        {"value", completionDocumentation[*index]}};
            }
            reply(id, std::move(item));
        }

        inline bool handle(const json::Object& request, const json::Value* id, const Timing& timing) {
            auto method = request.getString("method");
            if (!method) {
                if (!request.get("result") && !request.get("error")) reject(nullptr, -32600, "Invalid request");
                return false;
            }
            json::Object empty;
            const auto* params = request.getObject("params");
            if (!params) params = &empty;
            if (*method == "initialize" && !initialized && id) {
                if (auto root = params->getString("rootUri"))
                    if (auto path = filePath(*root)) {
                        workspace.root = *path;
                        if (!params->get("workspaceFolders")) workspace.folders.push_back(Boot::PathIdentity(*path).canonical);
                    }
                workspace.changeFolders(params->getArray("workspaceFolders"));
                workspace.configure(params->getObject("initializationOptions"));
                refreshProgramInputs({}, true);
                json::Object sync{{"openClose", true}, {"change", 1}, {"save", true}};
                json::Object capabilities{{"positionEncoding", "utf-16"}, {"textDocumentSync", std::move(sync)}};
                capabilities["definitionProvider"] = true;
                capabilities["referencesProvider"] = true;
                capabilities["renameProvider"] = json::Object{{"prepareProvider", true}};
                capabilities["documentSymbolProvider"] = true;
                capabilities["workspaceSymbolProvider"] = true;
                capabilities["implementationProvider"] = true;
                capabilities["typeDefinitionProvider"] = true;
                capabilities["workspace"] = json::Object{{"workspaceFolders", json::Object{{"supported", true}, {"changeNotifications", true}}}};
                capabilities["hoverProvider"] = true;
                capabilities["foldingRangeProvider"] = json::Object{
                    {"documentSelector", json::Array{json::Object{{"language", "aoo"}}}}
                };
                capabilities["documentHighlightProvider"] = true;
                capabilities["semanticTokensProvider"] = semanticTokensProvider();
                capabilities["inlayHintProvider"] = true;
                capabilities["codeActionProvider"] = json::Object{{"codeActionKinds", json::Array{"quickfix"}}};
                capabilities["completionProvider"] = json::Object{{"resolveProvider", true}, {"triggerCharacters", json::Array{".", ":", ">", "#", "{", "<"}}};
                capabilities["signatureHelpProvider"] = json::Object{{"triggerCharacters", json::Array{"(", ",", "<"}}};
                if (const auto* client = params->getObject("capabilities")) {
                    bool honorsRenameAnnotations = false;
                    if (const auto* document = client->getObject("textDocument")) {
                        if (const auto* definition = document->getObject("definition"))
                            definitionLinks = definition->getBoolean("linkSupport").value_or(false);
                        if (const auto* completion = document->getObject("completion"))
                            if (const auto* item = completion->getObject("completionItem")) {
                                snippets = item->getBoolean("snippetSupport").value_or(false);
                                labelDetails = item->getBoolean("labelDetailsSupport").value_or(false);
                            }
                        if (const auto* hover = document->getObject("hover"))
                            if (const auto* formats = hover->getArray("contentFormat"))
                                for (const auto& format : *formats)
                                    if (format.getAsString() == "markdown") markdown = true;
                        if (const auto* rename = document->getObject("rename"))
                            honorsRenameAnnotations = rename->getBoolean("honorsChangeAnnotations").value_or(false);
                    }
                    if (const auto* features = client->getObject("workspace")) {
                        if (const auto* edit = features->getObject("workspaceEdit"))
                            renameAnnotations = honorsRenameAnnotations && edit->getObject("changeAnnotationSupport");
                        if (const auto* tokens = features->getObject("semanticTokens"))
                            semanticRefresh = tokens->getBoolean("refreshSupport").value_or(false);
                        if (const auto* hints = features->getObject("inlayHint"))
                            inlayRefresh = hints->getBoolean("refreshSupport").value_or(false);
                    }
                }
                reply(*id, json::Object{{"capabilities", std::move(capabilities)}, {"serverInfo", json::Object{{"name", "aoo"}}}});
                initialized = true;
                return false;
            }
            if (!initialized || shutdown) {
                if (id) reject(*id, shutdown ? -32600 : -32002, shutdown ? "Server is shutting down" : "Server not initialized");
                return false;
            }
            if (*method == "shutdown" && id) {
                if (log.enabled(PerformanceLog::Info)) log.write("info", "Server stopping");
                shutdown = true;
                stopAnalysis(true);
                reply(*id, nullptr);
            }
            else if (*method == "$/cancelRequest" && !id) {
                if (const auto* cancelled = params->get("id")) cancel(*cancelled);
            }
            else if (id && (*method == "textDocument/completion" || *method == "textDocument/signatureHelp"))
                return requestCursor(*id, *method, *params, timing);
            else if (id && projectMethod(*method)) return requestProject(*id, *method, *params, timing);
            else if (!id && *method == "workspace/didChangeWorkspaceFolders") {
                if (const auto* event = params->getObject("event")) {
                    cancelOtherCursors(true);
                    cancelProjects(true);
                    workspace.changeFolders(event->getArray("added"), event->getArray("removed"));
                }
            }
#ifdef AOO_DEBUG
            else if (id && *method == "aoo/cursorTypes") return requestCursor(*id, *method, *params, timing);
#endif
            else if (!id && *method == "aoo/cursorMoved") {
                const auto* position = params->getObject("position");
                if (const auto uri = params->getString("uri"); position && uri) {
                    if (const auto doc = workspace.documents.find(uri->str()); doc != workspace.documents.end() && doc->second.isAOO)
                        lastAOO = doc->first;
                    cancelWaitingCursors([&](const auto&, const auto& queued) {
                        const auto* document = queued.getObject("textDocument");
                        const auto* before = queued.getObject("position");
                        return document && document->getString("uri") == uri && before && !samePosition(*before, *position);
                    });
                    for (auto& slot : cursorRequests)
                        if (slot && slot->job->uri == *uri && !samePosition(slot->position, *position)) cancelCursor(slot, true);
                }
            }
            else if (id && *method == "completionItem/resolve") resolveCompletion(*id, *params);
            else if ((*method == "aoo/programs" || *method == "aoo/selectProgram") && id) {
                const bool select = *method == "aoo/selectProgram";
                const auto uri = params->getString("uri").value_or("").str();
                if (const auto doc = workspace.documents.find(uri); doc != workspace.documents.end() && doc->second.isAOO) lastAOO = uri;
                auto info = workspace.programInfo(*params, select);
                if (select) reconcile(*method, {});
                if (params->getBoolean("forRun").value_or(false))
                    return query(*id, *method, *params, timing, uri, std::move(info));
                reply(*id, std::move(info));
            }
            else if (*method == "workspace/didChangeWatchedFiles" && !id) {
                std::map<std::filesystem::path, unsigned, Boot::PathLess> distinct;
                if (const auto* changes = params->getArray("changes"))
                    for (const auto& change : *changes)
                        if (const auto* item = change.getAsObject()) {
                            const auto kind = item->getInteger("type").value_or(2);
                            if (kind >= 1 && kind <= 3)
                                if (const auto path = filePath(item->getString("uri").value_or("")))
                                    distinct[*path] |= 1u << kind;
                        }
                std::vector<Boot::PathIdentity> identities;
                std::vector<PathChange> paths;
                for (const auto& [path, kinds] : distinct) {
                    identities.emplace_back(path);
                    const auto& identity = identities.back();
                    paths.push_back({identity, kinds, identity.directory() || !identity.id});
                }
                workspace.refreshIdentities(identities);
                for (std::size_t i = paths.size(); i < identities.size(); ++i)
                    paths.push_back({std::move(identities[i]), 1u << 3, false});
                reconcile(*method, paths);
            }
            else if (id && *method == "textDocument/codeAction") {
                const auto* document = params->getObject("textDocument");
                const auto uri = document ? document->getString("uri").value_or("").str() : std::string{};
                json::Array actions;
                if (auto owner = owners.find(uri); owner != owners.end()) {
                    const auto& state = active.at(owner->second);
                    if (state.ready())
                        if (const auto file = state.cached->diagnostics.find(uri); file != state.cached->diagnostics.end())
                            actions = file->second.actions(uri, workspace.documents.at(uri).version, *params);
                }
                reply(*id, std::move(actions));
            }
            else if (id && (*method == "textDocument/definition" || *method == "textDocument/hover"
                || *method == "textDocument/foldingRange" || *method == "textDocument/documentHighlight"
                || *method == "textDocument/references" || *method == "textDocument/semanticTokens/full" || *method == "textDocument/inlayHint")) {
                const auto* document = params->getObject("textDocument");
                const auto uri = document ? document->getString("uri").value_or("").str() : std::string{};
                const auto doc = workspace.documents.find(uri);
                if (doc != workspace.documents.end() && !doc->second.isAOO && *method == "textDocument/references"
                    && llvm::StringRef(SourceInputs::utf8(doc->second.path.extension())).equals_insensitive(".h"))
                    return requestProject(*id, *method, *params, timing);
                if (doc != workspace.documents.end() && !doc->second.isAOO &&
                    (*method == "textDocument/foldingRange" || *method == "textDocument/documentHighlight")) {
                    reply(*id, nullptr);
                    return false;
                }
                return query(*id, *method, *params, timing, uri);
            }
            else if (id) reject(*id, -32601, "Method not found");
            else {
                if (*method == "workspace/didChangeConfiguration") {
                    const auto* settings = params->getObject("settings");
                    configureLog(settings);
                    if (settings) {
                        if (const auto* inner = settings->getObject("aoo")) settings = inner;
                        if (settings->getString("logLevel") && !settings->get("programs")) return false;
                    }
                }
                const auto* document = params->getObject("textDocument");
                const auto uri = document ? document->getString("uri").value_or("").str() : std::string{};
                if (*method == "textDocument/didSave") {
                    const auto doc = workspace.documents.find(uri);
                    if (doc != workspace.documents.end() && doc->second.identity) {
                        // Full synchronization already supplies the text. A save
                        // only changes inputs here if the disk identity changes.
                        std::vector<Boot::PathIdentity> paths{Boot::PathIdentity(doc->second.path)};
                        workspace.refreshIdentities(paths);
                        if (paths.size() > 1) {
                            std::vector<PathChange> events;
                            for (auto& path : paths) events.push_back({std::move(path), 1u << 2, false});
                            reconcile(*method, events, uri);
                        }
                    }
                } else {
                    const auto& completion = cursorSlot(CursorQueryKind::Completion);
                    Boot::SourceOverrides::Text previousText;
                    if (*method == "textDocument/didChange" && completion && completion->job->uri == uri)
                        if (const auto doc = workspace.documents.find(uri); doc != workspace.documents.end()) previousText = doc->second.text;
                    if (workspace.update(*method, *params)) {
                        std::vector<PathChange> paths;
                        auto add = [&](Boot::PathIdentity identity) {
                            // Opening an on-disk file changes the overlay. A missing open or closed file can change membership.
                            paths.push_back({std::move(identity), *method == "textDocument/didChange" ? 0 : 1u << 2, false});
                        };
                        if (auto doc = workspace.documents.find(uri); doc != workspace.documents.end() && doc->second.identity)
                            add(*doc->second.identity);
                        else if (const auto path = filePath(uri)) add(Boot::PathIdentity(*path));
                        const bool continuing = previousText && completionEdit(*previousText, *workspace.documents.at(uri).text,
                            params->getArray("contentChanges"));
                        reconcile(*method, paths, uri, continuing);
                    }
                }
            }
            for (const auto& error : workspace.configurationErrors) {
                if (log.enabled(PerformanceLog::Error)) log.write("error", "Invalid program configuration");
                showError(error);
            }
            workspace.configurationErrors.clear();
            return false;
        }
    };
} // namespace AOO::LSP