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

#include "Diagnostics.hpp"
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
            // Only this thread owns the workspace and writes messages. The
            // reader can keep accepting changes while the compiler is busy.
            std::jthread reader([this] { read(); });
            for (;;) {
                std::unique_lock lock(mutex);
                auto ready = [&] { return closed || !messages.empty(); };
                if (!dirty) changed.wait(lock, ready);
                else if (!changed.wait_until(lock, deadline, ready)) {
                    lock.unlock();
                    check();
                    continue;
                }
                if (messages.empty()) break;
                auto [message, received, description] = std::move(messages.front());
                messages.pop_front();
                lock.unlock();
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
                try {
                    handle(*request, id);
                } catch (const std::exception& error) {
                    if (log.enabled(PerformanceLog::Error))
                        log.write("error", "Failed to handle " + method.value_or("message").str());
                    if (id) reject(*id, -32602, json::fixUTF8(error.what()));
                    else showError(error.what());
                }
                if (!description.empty() && log.enabled(PerformanceLog::Info)) {
                    const auto processed = Clock::now() - started;
                    const auto queued = received == Clock::time_point{} ? Clock::duration::zero() : started - received;
                    log.write("info", std::format("Request completed {} total={} ms queued={} ms handling={} ms",
                        description, log.milliseconds(queued + processed), log.milliseconds(queued), log.milliseconds(processed)));
                }
            }
            if (log.enabled(PerformanceLog::Info)) log.write("info", shutdown ? "Server stopped" : "Server stopped without shutdown");
            return shutdown ? 0 : 1;
        }

    private:
        using Clock = PerformanceLog::Clock;

        std::filesystem::path executable;
        PerformanceLog log;
        std::size_t analysisID = 0;
        std::string invalidatedBy;
        Workspace workspace;
        std::set<std::string> published;
        std::optional<Analysis> snapshot;
        bool semanticRefresh = false;
        bool inlayRefresh = false;
        bool definitionLinks = false;
        bool markdown = false;
        std::size_t refreshID = 0;
        bool initialized = false, shutdown = false, dirty = false;
        std::chrono::steady_clock::time_point deadline;
        std::mutex mutex;
        std::condition_variable changed;
        struct Message {
            std::optional<json::Value> body;
            Clock::time_point received;
            std::string description;
        };
        std::deque<Message> messages;
        bool closed = false;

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

        inline void schedule(llvm::StringRef reason) {
            if (log.enabled(PerformanceLog::Info)) invalidatedBy = reason.str();
            else invalidatedBy.clear();
            if (log.enabled(PerformanceLog::Verbose))
                log.write("verbose", "Snapshot invalidated by " + reason.str());
            snapshot.reset();
            dirty = true;
            deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        }

        inline Analysis& analysis(llvm::StringRef trigger) {
            if (snapshot) {
                if (log.enabled(PerformanceLog::Verbose))
                    log.write("verbose", "Snapshot reused for " + trigger.str());
                return *snapshot;
            }
            if (!log.enabled(PerformanceLog::Info)) {
                snapshot = analyze(workspace, executable, markdown, log, nullptr);
                return *snapshot;
            }
            auto pending = [this] {
                std::lock_guard lock(mutex);
                return messages.size();
            };
            AnalysisLog task(log, ++analysisID, pending);
            log.write("info", std::format("Analysis #{} started trigger={} reason={} openFiles={} configuredPrograms={}",
                task.id, trigger.str(), invalidatedBy.empty() ? "no snapshot" : invalidatedBy, workspace.documents.size(), workspace.programs.size()));
            snapshot = analyze(workspace, executable, markdown, log, &task);
            log.write("info", std::format("Analysis #{} finished programs={} files={} duration={} ms",
                task.id, snapshot->programs, snapshot->files, log.milliseconds(Clock::now() - task.started)));
            return *snapshot;
        }

        inline json::Value navigate(llvm::StringRef method, const json::Object& params) {
            const auto* document = params.getObject("textDocument");
            if (!document) return nullptr;
            const auto uri = document->getString("uri").value_or("").str();
            const auto it = workspace.documents.find(uri);
            if (it == workspace.documents.end() || it->second.path.extension() == ".h") return nullptr;
            if ((method == "textDocument/foldingRange" || method == "textDocument/documentHighlight") && !it->second.isAOO) return nullptr;
            // A request may arrive before the diagnostic timer fires.
            const auto& files = analysis(method).navigation;
            const auto file = files.find(uri);
            if (file == files.end()) {
                if (method == "textDocument/documentHighlight") return json::Array{};
                return nullptr;
            }
            return file->second.query(method, params, definitionLinks);
        }

        inline void check() {
            dirty = false;
            try {
                auto& results = analysis("diagnostics").diagnostics;
                {
                    std::lock_guard lock(mutex);
                    if (closed) return;
                    if (!messages.empty()) {
                        dirty = true;
                        return;
                    }
                }
                publish(workspace, results, published);
                if (!snapshot->navigation.empty()) {
                    if (semanticRefresh) send(json::Object{{"id", ++refreshID}, {"method", "workspace/semanticTokens/refresh"}});
                    if (inlayRefresh) send(json::Object{{"id", ++refreshID}, {"method", "workspace/inlayHint/refresh"}});
                }
            } catch (const std::exception& error) {
                if (log.enabled(PerformanceLog::Error)) log.write("error", "Failed to analyze or publish diagnostics");
                showError(std::string("AOO analysis failed. ") + error.what());
            }
        }

        inline void handle(const json::Object& request, const json::Value* id) {
            auto method = request.getString("method");
            if (!method) {
                if (!request.get("result") && !request.get("error")) reject(nullptr, -32600, "Invalid request");
                return;
            }
            json::Object empty;
            const auto* params = request.getObject("params");
            if (!params) params = &empty;
            if (*method == "initialize" && !initialized && id) {
                if (auto root = params->getString("rootUri"))
                    if (auto path = filePath(*root)) workspace.root = *path;
                workspace.configure(params->getObject("initializationOptions"));
                json::Object sync{{"openClose", true}, {"change", 1}, {"save", true}};
                json::Object capabilities{{"positionEncoding", "utf-16"}, {"textDocumentSync", std::move(sync)}};
                capabilities["definitionProvider"] = true;
                capabilities["hoverProvider"] = true;
                capabilities["foldingRangeProvider"] = json::Object{
                    {"documentSelector", json::Array{json::Object{{"language", "aoo"}}}}
                };
                capabilities["documentHighlightProvider"] = true;
                capabilities["semanticTokensProvider"] = semanticTokensProvider();
                capabilities["inlayHintProvider"] = true;
                capabilities["codeActionProvider"] = json::Object{{"codeActionKinds", json::Array{"quickfix"}}};
                if (const auto* client = params->getObject("capabilities")) {
                    if (const auto* document = client->getObject("textDocument")) {
                        if (const auto* definition = document->getObject("definition"))
                            definitionLinks = definition->getBoolean("linkSupport").value_or(false);
                        if (const auto* hover = document->getObject("hover"))
                            if (const auto* formats = hover->getArray("contentFormat"))
                                for (const auto& format : *formats)
                                    if (format.getAsString() == "markdown") markdown = true;
                    }
                    if (const auto* features = client->getObject("workspace")) {
                        if (const auto* tokens = features->getObject("semanticTokens"))
                            semanticRefresh = tokens->getBoolean("refreshSupport").value_or(false);
                        if (const auto* hints = features->getObject("inlayHint"))
                            inlayRefresh = hints->getBoolean("refreshSupport").value_or(false);
                    }
                }
                reply(*id, json::Object{{"capabilities", std::move(capabilities)}, {"serverInfo", json::Object{{"name", "aoo"}}}});
                initialized = true;
                return;
            }
            if (!initialized || shutdown) {
                if (id) reject(*id, shutdown ? -32600 : -32002, shutdown ? "Server is shutting down" : "Server not initialized");
                return;
            }
            if (*method == "shutdown" && id) {
                if (log.enabled(PerformanceLog::Info)) log.write("info", "Server stopping");
                shutdown = true;
                dirty = false;
                reply(*id, nullptr);
            }
            else if ((*method == "aoo/programs" || *method == "aoo/selectProgram") && id) {
                bool select = *method == "aoo/selectProgram";
                reply(*id, workspace.programInfo(*params, select, executable));
                if (select) schedule(*method);
            }
            else if (*method == "workspace/didChangeWatchedFiles" && !id) {
                // With no snapshot, the next analysis already reads from disk.
                if (snapshot && snapshot->inputs.affected(*params)) schedule(*method);
                else if (log.enabled(PerformanceLog::Verbose))
                    log.write("verbose", "Ignored workspace/didChangeWatchedFiles: no affected snapshot");
            }
            else if (id && *method == "textDocument/codeAction") {
                // Code actions never trigger analysis. Wait for diagnostics
                // for the current document version after any invalidation.
                const auto* document = params->getObject("textDocument");
                json::Array actions;
                if (snapshot && document) {
                    const auto uri = document->getString("uri").value_or("").str();
                    const auto file = snapshot->diagnostics.find(uri);
                    const auto doc = workspace.documents.find(uri);
                    if (file != snapshot->diagnostics.end() && doc != workspace.documents.end())
                        actions = file->second.actions(uri, doc->second.version, *params);
                }
                reply(*id, std::move(actions));
            }
            else if (id && (*method == "textDocument/definition" || *method == "textDocument/hover"
                || *method == "textDocument/foldingRange" || *method == "textDocument/documentHighlight"
                || *method == "textDocument/semanticTokens/full" || *method == "textDocument/inlayHint"))
                reply(*id, navigate(*method, *params));
            else if (id) reject(*id, -32601, "Method not found");
            else {
                if (*method == "workspace/didChangeConfiguration") {
                    const auto* settings = params->getObject("settings");
                    configureLog(settings);
                    if (settings) {
                        if (const auto* inner = settings->getObject("aoo")) settings = inner;
                        if (settings->getString("logLevel") && !settings->get("programs")) return;
                    }
                }
                if (workspace.update(*method, *params)) schedule(*method);
            }
            for (const auto& error : workspace.configurationErrors) {
                if (log.enabled(PerformanceLog::Error)) log.write("error", "Invalid program configuration");
                showError(error);
            }
            workspace.configurationErrors.clear();
        }
    };
} // namespace AOO::LSP