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
                auto message = std::move(messages.front());
                messages.pop_front();
                lock.unlock();
                if (!message) {
                    reject(nullptr, -32700, "Parse error");
                    continue;
                }
                auto* request = message->getAsObject();
                if (!request) {
                    reject(nullptr, -32600, "Invalid request");
                    continue;
                }
                const auto* id = request->get("id");
                try {
                    handle(*request, id);
                } catch (const std::exception& error) {
                    if (id) reject(*id, -32602, json::fixUTF8(error.what()));
                    else showError(error.what());
                }
            }
            return shutdown ? 0 : 1;
        }

    private:
        std::filesystem::path executable;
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
        std::deque<std::optional<json::Value>> messages;
        bool closed = false;

        inline void read() {
            while (auto body = readMessage()) {
                std::optional<json::Value> message;
                if (auto value = json::parse(*body)) {
                    const auto* object = value->getAsObject();
                    if (object && object->getString("method") == "exit") break;
                    message.emplace(std::move(*value));
                }
                else llvm::consumeError(value.takeError());
                {
                    std::lock_guard lock(mutex);
                    messages.push_back(std::move(message));
                }
                changed.notify_one();
            }
            {
                std::lock_guard lock(mutex);
                closed = true;
            }
            changed.notify_one();
        }

        inline void schedule() {
            snapshot.reset();
            dirty = true;
            deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        }

        inline Analysis& analysis() {
            if (!snapshot) snapshot = analyze(workspace, executable, markdown);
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
            const auto& files = analysis().navigation;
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
                auto& results = analysis().diagnostics;
                {
                    std::lock_guard lock(mutex);
                    if (closed) return;
                    if (!messages.empty()) {
                        dirty = true;
                        return;
                    }
                }
                publish(workspace, std::move(results), published);
                if (!snapshot->navigation.empty()) {
                    if (semanticRefresh) send(json::Object{{"id", ++refreshID}, {"method", "workspace/semanticTokens/refresh"}});
                    if (inlayRefresh) send(json::Object{{"id", ++refreshID}, {"method", "workspace/inlayHint/refresh"}});
                }
            } catch (const std::exception& error) {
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
                shutdown = true;
                dirty = false;
                reply(*id, nullptr);
            }
            else if ((*method == "aoo/programs" || *method == "aoo/selectProgram") && id) {
                bool select = *method == "aoo/selectProgram";
                reply(*id, workspace.programInfo(*params, select, executable));
                if (select) schedule();
            }
            else if (id && (*method == "textDocument/definition" || *method == "textDocument/hover"
                || *method == "textDocument/foldingRange" || *method == "textDocument/documentHighlight"
                || *method == "textDocument/semanticTokens/full" || *method == "textDocument/inlayHint"))
                reply(*id, navigate(*method, *params));
            else if (id) reject(*id, -32601, "Method not found");
            else if (workspace.update(*method, *params)) schedule();
            for (const auto& error : workspace.configurationErrors) showError(error);
            workspace.configurationErrors.clear();
        }
    };
} // namespace AOO::LSP