#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <CLI/CLI.hpp>

#include "AnalysisSession.hpp"
#include "boot/CommandLine.hpp"
#include "locations.hpp"

namespace AOO::LSP {
    struct Document {
        std::filesystem::path path;
        std::int64_t version;
        std::string text;
        std::string selection;
        bool isAOO;

        inline bool change(std::int64_t next, const json::Array& changes) {
            if (next <= version) return false;
            std::string updated = text;
            for (const auto& entry : changes) {
                const auto* edit = entry.getAsObject();
                if (!edit) return false;
                const auto replacement = edit->getString("text");
                if (!replacement) return false;
                if (auto* span = edit->getObject("range")) {
                    SourceFile file(0, {}, updated);
                    auto start = byteOffset(file, span->getObject("start"));
                    auto end = byteOffset(file, span->getObject("end"));
                    if (!start || !end || *end < *start) return false;
                    updated.replace(*start, *end - *start, replacement->str());
                }
                else updated = replacement->str();
            }
            version = next;
            text = std::move(updated);
            return true;
        }
    };

    struct Program {
        std::string name;
        Boot::CommandLine options;
        SourceInputs paths;

        inline bool contains(const Document& document) const {
            return !document.path.empty() && paths.contains(document.path);
        }

        static inline Program single(const Document& document) {
            Program result;
            if (document.path.empty()) result.options.literals.push_back(document.text);
            else {
                result.options.inputFiles.push_back(SourceInputs::utf8(document.path));
                result.paths.addFile(document.path);
            }
            return result;
        }
    };

    struct Workspace {
        std::filesystem::path root = std::filesystem::current_path();
        std::map<std::string, Document> documents;
        std::vector<Program> programs;
        Boot::SourceOverrides edits;
        std::vector<std::string> configurationErrors;

        inline void configure(const json::Object* settings) {
            programs.clear();
            configurationErrors.clear();
            if (!settings) return;
            if (auto* aoo = settings->getObject("aoo")) settings = aoo;
            // JSON objects do not preserve insertion order in LLVM. The
            // extension sends an ordered list so overlapping programs are stable.
            if (const auto* list = settings->getArray("programs")) {
                for (const auto& entry : *list)
                    if (auto* item = entry.getAsObject())
                        addProgram(item->getString("name").value_or(""), item->getArray("arguments"));
            }
            else if (const auto* object = settings->getObject("programs")) {
                for (const auto& [name, args] : *object) addProgram(name, args.getAsArray());
                std::ranges::sort(programs, {}, &Program::name);
            }
        }

        inline bool update(llvm::StringRef method, const json::Object& params) {
            if (method == "workspace/didChangeConfiguration") {
                configure(params.getObject("settings"));
                return true;
            }
            if (method == "workspace/didChangeWatchedFiles") return true;
            const auto* item = params.getObject("textDocument");
            if (!item) return false;
            const auto uri = item->getString("uri").value_or("").str();
            if (uri.empty()) return false;
            if (method == "textDocument/didClose") return documents.erase(uri) != 0;
            if (method == "textDocument/didSave") return true;
            const auto version = item->getInteger("version");
            if (!version) return false;
            if (method == "textDocument/didOpen") {
                const auto text = item->getString("text");
                if (!text) return false;
                auto path = filePath(uri);
                if (!path && !uri.starts_with("untitled:")) return false;
                documents.insert_or_assign(uri, Document{path.value_or(std::filesystem::path{}), *version, text->str(), {}, item->getString("languageId") == "aoo"});
                return true;
            }
            if (method == "textDocument/didChange") {
                auto it = documents.find(uri);
                auto* changes = params.getArray("contentChanges");
                return it != documents.end() && changes && it->second.change(*version, *changes);
            }
            return false;
        }

        inline void refresh() {
            edits.clear();
            for (const auto& [uri, doc] : documents)
                if (!doc.path.empty()) edits.emplace(doc.path, doc.text);
            for (auto& program : programs) {
                program.paths = {};
                program.paths.collect(program.options, root, edits);
            }
        }

        inline const Program* selected(const Document& doc) const {
            const Program* first = nullptr;
            for (const auto& program : programs) {
                if (!program.contains(doc)) continue;
                if (!first) first = &program;
                if (doc.selection == program.name) return &program;
            }
            return first;
        }

        inline std::string uriFor(const std::filesystem::path& path) const {
            for (const auto& [uri, doc] : documents)
                if (!doc.path.empty() && SourceInputs::samePath(doc.path, path)) return uri;
            return fileURI(path);
        }

        inline json::Object programInfo(const json::Object& params, bool select, const std::filesystem::path& executable) {
            auto it = documents.find(params.getString("uri").value_or("").str());
            if (it == documents.end()) throw std::invalid_argument("The AOO document is not open.");
            auto& doc = it->second;
            refresh();
            std::vector<std::string> choices;
            for (const auto& program : programs)
                if (program.contains(doc)) choices.push_back(program.name);
            if (select) {
                auto choice = params.getString("name").value_or("").str();
                if (std::ranges::find(choices, choice) == choices.end()) throw std::invalid_argument("The program does not contain this file.");
                doc.selection = choice;
            }
            auto single = Program::single(doc);
            const auto* program = selected(doc);
            if (!program) program = &single;
            json::Object result{{"programs", choices}, {"selected", program->name}};
            if (params.getBoolean("forRun").value_or(false)) {
                // Include open transitive headers in the save set. They can
                // affect the program even when only their includer is listed.
                Boot::AnalysisSession session(program->options, executable, program->paths, edits);
                if (std::ranges::any_of(edits, [](const auto& edit) { return edit.first.extension() == ".h"; }))
                    session.analyze(Boot::Stage::Names);
                json::Array files;
                for (const auto& [uri, input] : documents) {
                    if (input.path.empty()) continue;
                    const auto& included = session.headerDiagnostics.included;
                    if (session.paths.contains(input.path) || std::ranges::any_of(included, [&](const auto& file) { return SourceInputs::samePath(input.path, file); }))
                        files.push_back(uri);
                }
                result["files"] = std::move(files);
                result["arguments"] = program->options.runArguments();
            }
            return result;
        }

    private:
        inline void addProgram(llvm::StringRef name, const json::Array* args) {
            try {
                if (name.empty() || !args) throw std::invalid_argument("Expected a program name and a list of arguments.");
                Program program;
                program.name = name.str();
                std::vector<std::string> arguments;
                for (const auto& value : *args) {
                    auto text = value.getAsString();
                    if (!text) throw std::invalid_argument("All program arguments must be strings.");
                    arguments.push_back(text->str());
                }
                CLI::App app;
                program.options.configure(app);
                std::ranges::reverse(arguments);
                app.parse(arguments);
                if (program.options.inputFiles.empty()) throw std::invalid_argument("No program files specified.");
                for (auto& path : program.options.includePaths) path = SourceInputs::utf8(root / SourceInputs::filesystemPath(path));
                programs.push_back(std::move(program));
            } catch (const std::exception& error) {
                configurationErrors.push_back("aoo.programs[" + name.str() + "] " + error.what());
            }
        }
    };
} // namespace AOO::LSP