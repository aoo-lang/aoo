#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <CLI/CLI.hpp>

#include "boot/CommandLine.hpp"
#include "WatchedInputs.hpp"
#include "locations.hpp"

namespace AOO::LSP {
    struct Document {
        std::filesystem::path path;
        std::int64_t version;
        Boot::SourceOverrides::Text text;
        std::string selection;
        bool isAOO;
        std::optional<Boot::PathIdentity> identity;
        bool hasTypedNavigation = false;

        inline bool change(std::int64_t next, const json::Array& changes) {
            if (next <= version) return false;
            std::string updated = *text;
            for (const auto& entry : changes) {
                const auto* edit = entry.getAsObject();
                if (!edit) return false;
                const auto replacement = edit->getString("text");
                if (!replacement) return false;
                if (auto* span = edit->getObject("range")) {
                    Frontend::SourceFile file(0, {}, updated);
                    auto start = byteOffset(file, span->getObject("start"));
                    auto end = byteOffset(file, span->getObject("end"));
                    if (!start || !end || *end < *start) return false;
                    updated.replace(*start, *end - *start, replacement->str());
                }
                else updated = replacement->str();
            }
            version = next;
            text = std::make_shared<const std::string>(std::move(updated));
            return true;
        }
    };

    struct ProgramInputs {
        SourceInputs paths;
        Boot::PathIndex<std::filesystem::path> members;
        Boot::PathIdentities identities;
        WatchedInputs watched;

        inline bool unchangedFile(const Boot::PathIdentity& path) const {
            if (!path.id || path.directory()) return false;
            const auto* spelling = members.find(path);
            const auto* before = spelling ? identities.find(*spelling) : nullptr;
            const Boot::PathLess less;
            return before && before->id == path.id &&
                !less(before->canonical, path.canonical) && !less(path.canonical, before->canonical);
        }
    };

    struct Program {
        std::size_t id = 0;
        std::string name;
        std::vector<std::string> arguments;
        Boot::CommandLine options;
        std::shared_ptr<const ProgramInputs> input;

        inline bool contains(const Document& document) const {
            return input && document.identity && input->members.find(*document.identity);
        }

        inline std::shared_ptr<const Program> collect(const std::filesystem::path& root, const Boot::SourceOverrides& edits,
            llvm::function_ref<void()> check) const {
            auto result = std::make_shared<Program>(*this);
            auto collected = std::make_shared<ProgramInputs>();
            collected->paths.collect(options, root, edits, &collected->identities, check);
            for (const auto* list : {&collected->paths.files, &collected->paths.headers, &collected->paths.objects})
                for (const auto& path : *list) {
                    check();
                    collected->members.add(collected->identities.get(path), path);
                }
            collected->watched.add(collected->paths, collected->identities);
            result->input = std::move(collected);
            return result;
        }

        static inline std::shared_ptr<const Program> single(const Document& document) {
            auto result = std::make_shared<Program>();
            auto input = std::make_shared<ProgramInputs>();
            if (document.path.empty()) result->options.literals.push_back(*document.text);
            else {
                result->options.inputFiles.push_back(SourceInputs::utf8(document.path));
                input->paths.addFile(document.path);
            }
            result->input = std::move(input);
            return result;
        }
    };

    struct WorkspaceInputs {
        Boot::SourceOverrides edits;
        Boot::PathIndex<std::string> uris;
        std::map<std::filesystem::path, std::string> exactURIs;
        std::map<std::string, Document> documents;

        static inline WorkspaceInputs freeze(const std::map<std::string, Document>& documents,
            Boot::PathIdentities* current = nullptr) {
            WorkspaceInputs view;
            view.documents = documents;
            for (auto& [uri, doc] : view.documents) {
                if (!doc.identity) continue;
                if (current) doc.identity = current->get(doc.path);
                view.edits.add(doc.path, *doc.identity, doc.text);
                view.uris.add(*doc.identity, uri);
            }
            for (const auto& [uri, doc] : view.documents)
                if (doc.identity) view.exactURIs.try_emplace(doc.path, *view.uris.find(*doc.identity));
            return view;
        }

        inline const std::string* openURI(const std::filesystem::path& path, Boot::PathIdentities& identities) const {
            if (auto it = exactURIs.find(path); it != exactURIs.end()) return &it->second;
            if (exactURIs.empty()) return nullptr;
            return uris.find(identities.get(path));
        }

        inline std::string uriFor(const std::filesystem::path& path, Boot::PathIdentities& identities) const {
            if (const auto* uri = openURI(path, identities)) return *uri;
            return fileURI(path);
        }
    };

    struct Workspace {
        std::filesystem::path root = std::filesystem::current_path();
        std::vector<std::filesystem::path> folders;
        std::map<std::string, Document> documents;
        std::vector<std::shared_ptr<const Program>> programs;
        std::vector<std::string> configurationErrors;
        std::shared_ptr<const WorkspaceInputs> frozen;
        std::size_t nextProgram = 0;

        inline void changeFolders(const json::Array* added, const json::Array* removed = nullptr) {
            const Boot::PathLess less;
            const auto visit = [&](const json::Array* entries, auto act) {
                if (entries) for (const auto& entry : *entries)
                    if (const auto* folder = entry.getAsObject())
                        if (const auto uri = folder->getString("uri"))
                            if (const auto path = filePath(*uri)) act(Boot::PathIdentity(*path).canonical);
            };
            const auto equal = [&](const auto& a, const auto& b) { return !less(a, b) && !less(b, a); };
            visit(removed, [&](const auto& path) { std::erase_if(folders, [&](const auto& entry) { return equal(entry, path); }); });
            visit(added, [&](const auto& path) {
                if (std::ranges::none_of(folders, [&](const auto& entry) { return equal(entry, path); })) folders.push_back(path);
            });
        }

        inline void configure(const json::Object* settings) {
            auto previous = std::move(programs);
            programs.clear();
            configurationErrors.clear();
            if (!settings) return;
            if (auto* aoo = settings->getObject("aoo")) settings = aoo;
            // JSON objects do not preserve insertion order in LLVM. The
            // extension sends an ordered list so overlapping programs are stable.
            if (const auto* list = settings->getArray("programs")) {
                for (const auto& entry : *list)
                    if (auto* item = entry.getAsObject())
                        addProgram(item->getString("name").value_or(""), item->getArray("arguments"), previous);
            }
            else if (const auto* object = settings->getObject("programs")) {
                for (const auto& [name, args] : *object) addProgram(name, args.getAsArray(), previous);
                std::ranges::sort(programs, {}, [](const auto& program) { return program->name; });
            }
        }

        inline bool update(llvm::StringRef method, const json::Object& params) {
            if (method == "workspace/didChangeConfiguration") {
                configure(params.getObject("settings"));
                return true;
            }
            const auto* item = params.getObject("textDocument");
            if (!item) return false;
            const auto uri = item->getString("uri").value_or("").str();
            if (uri.empty()) return false;
            if (method == "textDocument/didClose") {
                if (!documents.erase(uri)) return false;
                frozen.reset();
                return true;
            }
            const auto version = item->getInteger("version");
            if (!version) return false;
            if (method == "textDocument/didOpen") {
                const auto text = item->getString("text");
                if (!text) return false;
                auto path = filePath(uri);
                if (!path && !uri.starts_with("untitled:")) return false;
                auto identity = path ? std::optional{Boot::PathIdentity(*path)} : std::nullopt;
                documents.insert_or_assign(uri, Document{path.value_or(std::filesystem::path{}), *version,
                    std::make_shared<const std::string>(text->str()), {}, item->getString("languageId") == "aoo", std::move(identity)});
                frozen.reset();
                return true;
            }
            if (method == "textDocument/didChange") {
                auto it = documents.find(uri);
                auto* changes = params.getArray("contentChanges");
                if (it == documents.end() || !changes || !it->second.change(*version, *changes)) return false;
                frozen.reset();
                return true;
            }
            return false;
        }

        inline std::shared_ptr<const WorkspaceInputs> inputs() {
            if (!frozen) frozen = std::make_shared<WorkspaceInputs>(WorkspaceInputs::freeze(documents));
            return frozen;
        }

        inline void refreshIdentities(std::vector<Boot::PathIdentity>& paths) {
            if (paths.empty()) return;
            Boot::PathIndex<bool> files;
            std::set<std::filesystem::path, Boot::PathLess> locations;
            for (const auto& path : paths) {
                files.add(path, true);
                locations.insert(path.absolute);
                locations.insert(path.canonical);
            }
            auto affected = [&](std::filesystem::path path) {
                while (path.has_relative_path()) {
                    if (locations.contains(path)) return true;
                    path = path.parent_path();
                }
                return false;
            };
            for (auto& [uri, doc] : documents) {
                if (!doc.identity || (!files.find(*doc.identity) &&
                    !affected(doc.identity->absolute) && !affected(doc.identity->canonical))) continue;
                auto updated = Boot::PathIdentity(doc.path);
                if (doc.identity->id == updated.id && doc.identity->canonical == updated.canonical) continue;
                paths.push_back(std::move(*doc.identity));
                doc.identity = std::move(updated);
                frozen.reset();
            }
        }

        inline const Program* selected(const Document& doc) const {
            const Program* first = nullptr;
            for (const auto& program : programs) {
                if (!program->contains(doc)) continue;
                if (!first) first = program.get();
                if (doc.selection == program->name) return program.get();
            }
            return first;
        }

        inline json::Object programInfo(const json::Object& params, bool select) {
            auto it = documents.find(params.getString("uri").value_or("").str());
            if (it == documents.end()) throw std::invalid_argument("The AOO document is not open.");
            auto& doc = it->second;
            std::vector<std::string> choices;
            for (const auto& program : programs)
                if (program->contains(doc)) choices.push_back(program->name);
            if (select) {
                auto choice = params.getString("name").value_or("").str();
                if (std::ranges::find(choices, choice) == choices.end()) throw std::invalid_argument("The program does not contain this file.");
                doc.selection = choice;
            }
            const auto* program = selected(doc);
            return json::Object{{"programs", choices}, {"selected", program ? program->name : std::string{}}};
        }

    private:
        inline void addProgram(llvm::StringRef name, const json::Array* args, std::vector<std::shared_ptr<const Program>>& previous) {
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
                const auto old = std::ranges::find_if(previous, [&](const auto& entry) {
                    return entry && entry->name == program.name && entry->arguments == arguments;
                });
                if (old != previous.end()) {
                    programs.push_back(std::move(*old));
                    return;
                }
                program.id = ++nextProgram;
                program.arguments = arguments;
                CLI::App app;
                program.options.configure(app);
                std::ranges::reverse(arguments);
                app.parse(arguments);
                if (program.options.inputFiles.empty()) throw std::invalid_argument("No program files specified.");
                for (auto& path : program.options.includePaths) path = SourceInputs::utf8(root / SourceInputs::filesystemPath(path));
                programs.push_back(std::make_shared<Program>(std::move(program)));
            } catch (const std::exception& error) {
                configurationErrors.push_back("aoo.programs[" + name.str() + "] " + error.what());
            }
        }
    };
} // namespace AOO::LSP