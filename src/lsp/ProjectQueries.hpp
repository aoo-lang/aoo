#pragma once

#include "ProjectIndex.hpp"

namespace AOO::LSP {
    struct ProjectRequest {
        std::string method;
        json::Object params;
        std::vector<std::shared_ptr<const Program>> programs;
        std::vector<std::filesystem::path> folders;
        bool annotations = false;
    };

    struct ProjectReply {
        json::Value value = nullptr;
        std::string error;
    };

    inline bool projectMethod(llvm::StringRef method) {
        return method == "textDocument/prepareRename" || method == "textDocument/rename"
            || method == "textDocument/typeDefinition" || method == "textDocument/implementation"
            || method == "textDocument/documentSymbol" || method == "workspace/symbol" || method == "aoo/memoryLayout";
    }

    inline ProjectIndex analyzeProject(const Program& program, const WorkspaceInputs& frozen,
        const std::string& uri, const ProjectRequest& request, const std::filesystem::path& executable,
        Boot::HeaderCache& headers, llvm::function_ref<void()> check) {
        Boot::PathIdentities identities;
        const auto workspace = WorkspaceInputs::freeze(frozen.documents, &identities);
        std::map<Frontend::FileID, std::string> opened;
        auto options = program.options;
        if (!options.literals.empty() && uri.starts_with("untitled:"))
            if (const auto doc = workspace.documents.find(uri); doc != workspace.documents.end())
                options.literals = {*doc->second.text};
        Boot::AnalysisSession session(options, executable, program.input->paths, workspace.edits, &headers,
            &identities, check, [&](const auto& source, const auto* path) {
                const auto* open = path ? workspace.openURI(*path, identities) : &uri;
                if (open) opened.emplace(source.id(), *open);
            });
        const bool symbols = request.method == "workspace/symbol" || request.method == "textDocument/documentSymbol";
        const auto stage = symbols ? Boot::Stage::Names : request.method == "textDocument/rename" ? Boot::Stage::MIR : Boot::Stage::Types;
        session.analyze(stage, false, true, {}, {}, check, program.id == 0, nullptr, nullptr, request.method == "aoo/memoryLayout");
        if (request.method == "aoo/memoryLayout") {
            ProjectIndex index;
            index.memoryLayout = json::Object{{"status", "unavailable"}, {"message", "The current program could not be analyzed."}};
            if (!session.index || session.types.stopped) return index;
            const auto file = std::ranges::find_if(opened, [&](const auto& item) { return item.second == uri; });
            if (file == opened.end()) return index;
            const auto& source = session.sources.file(file->first);
            if (const auto offset = byteOffset(source, request.params.getObject("position"))) {
                MemoryLayouts layouts(session);
                const auto selection = layouts.select(Declarations{session}, file->first, *offset);
                if (selection.subject.empty()) {
                    const auto syntax = std::ranges::find_if(session.syntax, [&](const auto& item) { return item.source.id() == file->first; });
                    if (syntax != session.syntax.end() && std::ranges::any_of(syntax->parsed.diagnostics, [&](const auto& issue) {
                        return issue.severity == Frontend::DiagnosticSeverity::Error
                            && source.lineIndex(issue.range.begin) == source.lineIndex(*offset);
                    })) return index;
                }
                index.memoryLayout = layouts.query(selection, request.params, options.target);
            }
            return index;
        }
        if (!session.index || session.types.stopped) return {};
        SourceLocations locations{workspace, session, uri, identities, std::move(opened)};
        const auto bits = llvm::Triple(program.options.target).getArchPointerBitWidth();
        return ProjectBuilder{session, locations}.build(request.method, uri, request.params.getObject("position"), bits, check);
    }

    inline json::Object documentSymbol(const ProjectIndex& index, const ProjectSymbol& symbol) {
        json::Object result{{"name", symbol.name}, {"kind", symbol.kind}, {"range", index.rangeOf(symbol.extent)},
            {"selectionRange", index.rangeOf(symbol.selection)}};
        if (!symbol.children.empty()) {
            json::Array children;
            for (const auto& child : symbol.children) children.push_back(documentSymbol(index, child));
            result["children"] = std::move(children);
        }
        return result;
    }

    inline bool matchesSymbol(std::string_view name, std::string_view query) {
        for (std::size_t i = 0, j = 0; j < query.size();) {
            if (i == name.size()) return false;
            const auto scalar = Frontend::decodeUTF8(name, i);
            const auto next = Frontend::decodeUTF8(query, j);
            if (u_foldCase(scalar.value, U_FOLD_CASE_DEFAULT) == u_foldCase(next.value, U_FOLD_CASE_DEFAULT)) j += next.width;
            i += scalar.width;
        }
        return true;
    }

    struct RenameEdit {
        std::string text;
        std::optional<std::pair<std::size_t, std::size_t>> spelling;
        bool confirmation = false;
    };

    using RenameEdits = std::map<ProjectSpan, RenameEdit>;

    inline bool renameIdentifier(std::string_view text) {
        Frontend::SourceFile source(0, {}, std::string(text));
        const auto lexed = Frontend::lex(source);
        return !text.empty() && text != "self" && !Frontend::detail::isPrimitiveTypeName(text)
            && lexed.diagnostics.empty() && lexed.tokens.size() == 2 && lexed.tokens.front().kind == Frontend::TokenKind::Identifier
            && lexed.tokens.front().range.begin == 0 && lexed.tokens.front().range.end == text.size();
    }

    inline std::optional<std::filesystem::path> workspaceRelative(const std::string& uri, const std::vector<std::filesystem::path>& folders) {
        const auto path = filePath(uri);
        if (!path) return {};
        const auto canonical = Boot::PathIdentity(*path).canonical;
        const Boot::PathLess less;
        std::optional<std::filesystem::path> relative;
        for (const auto& folder : folders) {
            const auto [root, tail] = std::ranges::mismatch(folder, canonical, [&](const auto& a, const auto& b) {
                return !less(a, b) && !less(b, a);
            });
            if (root != folder.end()) continue;
            std::filesystem::path path;
            for (auto part = tail; part != canonical.end(); ++part) path /= *part;
            if (!relative || path.native().size() < relative->native().size()) relative = std::move(path);
        }
        return relative;
    }

    inline std::string renamePosition(const std::string& uri, std::size_t line, const ProjectRequest& request) {
        const auto path = workspaceRelative(uri, request.folders);
        const auto absolute = filePath(uri);
        auto name = path ? SourceInputs::utf8(*path) : absolute ? SourceInputs::utf8(*absolute) : uri;
        if (path) std::ranges::replace(name, '\\', '/');
        return name + ":" + std::to_string(line);
    }

    inline std::string renamePosition(const ProjectIndex& program, const ProjectSpan& site, const ProjectRequest& request) {
        const auto point = program.files.at(site.uri).source.location(site.begin);
        return renamePosition(site.uri, point.line, request);
    }

    inline std::set<ProjectSpan> renameFamily(const std::vector<ProjectIndex>& programs, const ProjectSpan& target) {
        std::set<ProjectSpan> family{target};
        std::vector<ProjectSpan> pending{target};
        for (std::size_t i = 0; i < pending.size(); ++i)
            for (const auto& program : programs)
                if (const auto members = program.related.find(pending[i]); members != program.related.end())
                    for (const auto& member : members->second) if (family.insert(member).second) pending.push_back(member);
        return family;
    }

    inline std::optional<std::string> planRename(const std::vector<ProjectIndex>& programs, const std::set<ProjectSpan>& family,
        const ProjectRequest& request, std::string_view oldName, std::string_view name, RenameEdits& edits) {
        const auto add = [&](const ProjectSpan& at, RenameEdit edit) -> bool {
            const auto existing = edits.find(at);
            if (existing == edits.end()) edits.emplace(at, std::move(edit));
            else if (existing->second.text != edit.text || existing->second.spelling != edit.spelling) return false;
            else existing->second.confirmation |= edit.confirmation;
            return true;
        };
        const bool member = std::ranges::any_of(programs, [&](const auto& program) {
            return std::ranges::any_of(family, [&](const auto& target) {
                const auto entry = program.declarations.find(target);
                return entry != program.declarations.end() && (entry->second == SymbolKind::Method || entry->second == SymbolKind::Property
                    || entry->second == SymbolKind::EnumMember);
            });
        });
        for (const auto& program : programs) {
            if (std::ranges::none_of(family, [&](const auto& target) { return program.files.contains(target.uri); })) continue;
            if (!program.broken.empty())
                return "A syntax error can hide references at " + renamePosition(program, program.broken.begin()->second, request) + ".";
            for (const auto& [at, targets] : program.uses) {
                if (std::ranges::none_of(targets, [&](const auto& item) { return family.contains(item); })) continue;
                const auto input = program.files.find(at.uri);
                if (input == program.files.end() || input->second.header) return "C declarations cannot be renamed.";
                RenameEdit edit{std::string(name)};
                if (const auto pun = program.sharedSpellings.find(at); pun != program.sharedSpellings.end()) {
                    const auto& role = pun->second;
                    const bool left = family.contains(role.left);
                    const bool right = std::ranges::any_of(role.right, [&](const auto& target) { return family.contains(target); });
                    const bool other = std::ranges::any_of(role.right, [&](const auto& target) { return !family.contains(target); });
                    edit.confirmation = right && other;
                    if (left != right || edit.confirmation) {
                        const auto existing = program.text(at);
                        edit.text = role.capture ? "auto " : "";
                        const auto leftOffset = edit.text.size();
                        edit.text += left ? name : existing;
                        edit.text += " = ";
                        const auto rightOffset = edit.text.size();
                        edit.text += right ? name : existing;
                        edit.spelling.emplace(leftOffset, rightOffset);
                    }
                } else {
                    if (program.text(at) != oldName) continue;
                    edit.confirmation = std::ranges::any_of(targets, [&](const auto& item) { return !family.contains(item); });
                }
                edit.confirmation |= program.discardedUses.contains(at);
                if (!add(at, std::move(edit)))
                    return "The programs disagree on the spelling to change at " + renamePosition(program, at, request) + ".";
            }
            if (member) for (const auto& at : program.unresolvedMembers)
                if (program.text(at) == oldName && !edits.contains(at)) add(at, {std::string(name), {}, true});
            for (const auto& [at, targets] : program.ignoredUses)
                if (program.text(at) == oldName && std::ranges::any_of(targets, [&](const auto& item) { return family.contains(item); }))
                    add(at, {std::string(name), {}, true});
            for (const auto& token : program.discarded) {
                if (program.text(token.site) != oldName || edits.contains(token.site)) continue;
                const auto visible = program.visibleNames.find(token.site.uri);
                const bool possiblyUsed = member || std::ranges::any_of(family, [&](const auto& declaration) {
                    return (token.argument && program.namedParameters.contains(declaration))
                        || (token.qualified && program.qualifiedNames.contains(declaration))
                        || (visible != program.visibleNames.end() && visible->second.contains(declaration));
                });
                if (possiblyUsed) add(token.site, {std::string(name), {}, true});
            }
        }
        std::string uncertain;
        std::map<std::string, bool> checked;
        for (auto it = edits.begin(); it != edits.end();) {
            const auto& [at, edit] = *it;
            const auto [file, fresh] = checked.try_emplace(at.uri, false);
            if (fresh) file->second = workspaceRelative(at.uri, request.folders).has_value();
            if (!file->second && edit.confirmation) {
                it = edits.erase(it);
                continue;
            }
            const auto program = std::ranges::find_if(programs, [&](const auto& program) { return program.files.contains(at.uri); });
            if (!file->second)
                return "The rename would change a file outside the workspace at " + renamePosition(*program, at, request) + ".";
            if (edit.confirmation && !request.annotations) uncertain += "\n" + renamePosition(*program, at, request);
            ++it;
        }
        if (!uncertain.empty()) return "The client cannot confirm these uncertain references:" + uncertain;
        return {};
    }

    struct RenameOffsets {
        const RenameEdits& edits;
        std::map<ProjectSpan, std::ptrdiff_t> shifts;

        explicit RenameOffsets(const RenameEdits& edits) : edits(edits) {
            std::string_view file;
            std::ptrdiff_t shift = 0;
            for (const auto& [at, edit] : edits) {
                if (edit.confirmation) continue;
                if (file != at.uri) {
                    file = at.uri;
                    shift = 0;
                }
                shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(at.end - at.begin);
                shifts.emplace(at, shift);
            }
        }

        inline std::size_t before(const ProjectSpan& at) const {
            const auto next = shifts.lower_bound({at.uri, at.begin, 0});
            if (next == shifts.begin()) return at.begin;
            const auto& [site, shift] = *std::prev(next);
            return site.uri == at.uri ? static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at.begin) + shift) : at.begin;
        }

        inline ProjectSpan mapped(ProjectSpan at, const ProjectIndex& index) const {
            const auto begin = before(at);
            auto length = at.end - at.begin;
            const auto changed = edits.find(at);
            if (changed == edits.end() || changed->second.confirmation) return {at.uri, begin, begin + length};
            const auto& edit = changed->second;
            if (!edit.spelling) return {at.uri, begin, begin + edit.text.size()};
            const auto [left, right] = *edit.spelling;
            // A short capture or destructuring declaration is its left side.
            const auto local = index.sharedSpellings.find(at);
            const bool rightSide = local != index.sharedSpellings.end() && local->second.right.contains(at) && local->second.left != at;
            return rightSide ? ProjectSpan{at.uri, begin + right, begin + edit.text.size()}
                : ProjectSpan{at.uri, begin + left, begin + right - 3};
        }
    };

    inline WorkspaceInputs editedWorkspace(const WorkspaceInputs& inputs, const std::vector<ProjectIndex>& programs,
        const RenameEdits& edits) {
        auto documents = inputs.documents;
        std::string uri;
        std::string text;
        const auto save = [&] {
            if (uri.empty()) return;
            const auto path = *filePath(uri);
            const auto target = documents.find(uri);
            auto value = std::make_shared<const std::string>(std::move(text));
            if (target != documents.end()) target->second.text = std::move(value);
            else documents.emplace(uri, Document{path, 0, std::move(value), {}, true, Boot::PathIdentity(path)});
        };
        for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
            if (it->second.confirmation) continue;
            const auto& at = it->first;
            if (uri != at.uri) {
                save();
                uri = at.uri;
                const auto found = std::ranges::find_if(programs, [&](const auto& program) { return program.files.contains(uri); });
                text = found->files.at(uri).source.bytes();
            }
            text.replace(at.begin, at.end - at.begin, it->second.text);
        }
        save();
        return WorkspaceInputs::freeze(documents);
    }

    inline std::optional<std::string> verifyRename(const ProjectIndex& old, const ProjectIndex& updated, const RenameEdits& edits, const ProjectRequest& request,
        llvm::function_ref<void()> check) {
        const RenameOffsets offsets{edits};
        std::set<std::tuple<std::string, std::size_t, std::string>> errors;
        const auto code = [](const std::string& message) { return message.substr(0, message.find(' ')); };
        for (const auto& [at, message] : old.errors) errors.emplace(at.uri, offsets.before(at), code(message));
        std::set<ProjectSpan> uncertain;
        for (const auto& [at, edit] : edits) if (edit.confirmation) uncertain.insert(offsets.mapped(at, old));
        for (const auto& [at, message] : updated.errors) {
            if (errors.contains({at.uri, at.begin, code(message)})) continue;
            const auto site = uncertain.upper_bound({at.uri, at.end, std::numeric_limits<std::size_t>::max()});
            if (site != uncertain.begin()) {
                const auto& last = *std::prev(site);
                if (last.uri == at.uri && last.end >= at.begin) continue;
            }
            return "The rename adds an error at " + renamePosition(updated, at, request) + ": " + message;
        }
        if (!updated.broken.empty())
            return "The rename introduces a syntax error at " + renamePosition(updated, updated.broken.begin()->second, request) + ".";
        for (const auto& [at, targets] : old.uses) {
            check();
            if (targets.empty()) continue;
            const auto edit = edits.find(at);
            if (edit != edits.end() && edit->second.confirmation) continue;
            const auto matches = [&](const ProjectSpan& expected, const std::set<ProjectSpan>& wanted) {
                const auto current = updated.uses.find(expected);
                return current != updated.uses.end() && current->second == wanted;
            };
            const auto conflict = [&] {
                return "A reference would change its target at " + renamePosition(old, at, request) + ".";
            };
            if (edit != edits.end() && edit->second.spelling) {
                const auto& pun = old.sharedSpellings.at(at);
                const auto [left, right] = *edit->second.spelling;
                const auto begin = offsets.before(at);
                std::set<ProjectSpan> fields;
                for (const auto& target : pun.right) fields.insert(offsets.mapped(target, old));
                if (!matches({at.uri, begin + left, begin + right - 3}, {offsets.mapped(pun.left, old)})
                    || !matches({at.uri, begin + right, begin + edit->second.text.size()}, fields)) return conflict();
                continue;
            }
            std::set<ProjectSpan> wanted;
            for (const auto& target : targets) wanted.insert(offsets.mapped(target, old));
            if (!matches(offsets.mapped(at, old), wanted)) return conflict();
        }
        return {};
    }

    inline ProjectReply projectQuery(const ProjectRequest& request, const WorkspaceInputs& frozen, const std::string& uri,
        const std::filesystem::path& executable, Boot::HeaderCache& headers, llvm::function_ref<void()> check) {
        const auto run = [&](const Program& program, const WorkspaceInputs& input) {
            return analyzeProject(program, input, uri, request, executable, headers, check);
        };
        const auto method = llvm::StringRef(request.method);
        if (request.programs.empty()) return {json::Array{}};
        std::vector<ProjectIndex> programs;
        for (const auto& program : request.programs) programs.push_back(run(*program, frozen));
        if (method == "aoo/memoryLayout") return {std::move(programs.front().memoryLayout)};
        const auto& first = programs.front();
        if (method == "textDocument/documentSymbol") {
            json::Array result;
            if (const auto found = first.outlines.find(uri); found != first.outlines.end())
                for (const auto& symbol : found->second) result.push_back(documentSymbol(first, symbol));
            return {std::move(result)};
        }
        if (method == "workspace/symbol") {
            json::Array result;
            const auto query = request.params.getString("query").value_or("");
            const auto visit = [&](this const auto& visit, const ProjectSymbol& symbol, std::string_view parent) -> void {
                if (matchesSymbol(symbol.name, query))
                    result.push_back(json::Object{{"name", symbol.name}, {"kind", symbol.kind}, {"location", first.location(symbol.selection)},
                        {"containerName", parent.empty() ? symbol.module : std::string(parent)}});
                for (const auto& child : symbol.children) visit(child, symbol.module.empty() ? symbol.name : symbol.module + ":" + symbol.name);
            };
            for (const auto& [file, symbols] : first.outlines) for (const auto& symbol : symbols) visit(symbol, {});
            return {std::move(result)};
        }
        if (method == "textDocument/typeDefinition") {
            json::Array result;
            for (const auto& at : first.typeDefinitions) result.push_back(first.location(at));
            return {std::move(result)};
        }
        const auto* position = request.params.getObject("position");
        if (method == "textDocument/references" || method == "textDocument/implementation") {
            json::Array result;
            std::set<ProjectSpan> seen;
            for (const auto& program : programs) {
                const auto* at = program.select(uri, position);
                if (!at) continue;
                for (const auto& target : program.uses.at(*at)) {
                    if (method == "textDocument/implementation") {
                        std::set<ProjectSpan> visited;
                        std::vector<ProjectSpan> candidates{target, *at};
                        for (std::size_t i = 0; i < candidates.size(); ++i) {
                            const auto candidate = candidates[i];
                            if (!visited.insert(candidate).second) continue;
                            if (const auto alias = program.traitAliases.find(candidate); alias != program.traitAliases.end())
                                candidates.push_back(alias->second);
                            if (const auto alias = program.importOrigins.find(candidate); alias != program.importOrigins.end())
                                candidates.insert(candidates.end(), alias->second.begin(), alias->second.end());
                            if (const auto found = program.implementations.find(candidate); found != program.implementations.end())
                                for (const auto& implementation : found->second)
                                    if (seen.insert(implementation).second) result.push_back(program.location(implementation));
                        }
                    } else {
                        const auto usesHeader = [&](const ProjectSpan& resolved) {
                            if (resolved == target) return true;
                            const auto alias = program.importOrigins.find(resolved);
                            return alias != program.importOrigins.end() && alias->second.contains(target);
                        };
                        for (const auto& [site, targets] : program.uses)
                            if (!program.files.at(site.uri).header && std::ranges::any_of(targets, usesHeader) && seen.insert(site).second)
                                result.push_back(program.location(site));
                    }
                }
            }
            return {std::move(result)};
        }
        const auto* at = first.select(uri, position);
        const auto line = position ? position->getInteger("line").value_or(0) : 0;
        if (!at) return {nullptr, "There is no renameable identifier at " + renamePosition(uri, std::max<std::int64_t>(0, line) + 1, request) + "."};
        const auto source = renamePosition(first, *at, request);
        const auto& targets = first.uses.at(*at);
        if (targets.size() > 1 && !first.sharedSpellings.contains(*at)) return {nullptr, "The name at " + source + " may refer to several declarations."};
        const auto target = first.sharedSpellings.contains(*at) ? first.sharedSpellings.at(*at).left : *targets.begin();
        const auto existing = first.text(target);
        if (!renameIdentifier(existing) || first.files.at(target.uri).header || first.text(*at) != existing)
            return {nullptr, "Keywords, operators, built-in names and C declarations cannot be renamed at " + source + "."};
        const auto name = request.params.getString("newName").value_or(existing);
        if (!renameIdentifier(name)) return {nullptr, "The new name for " + source + " must be a valid AOO identifier."};
        const auto family = renameFamily(programs, target);
        RenameEdits edits;
        if (auto reason = planRename(programs, family, request, existing, name, edits)) return {nullptr, std::move(*reason)};
        if (method == "textDocument/prepareRename")
            return {json::Object{{"range", first.rangeOf(*at)}, {"placeholder", existing}}};
        if (name == existing) return {json::Object{{"documentChanges", json::Array{}}}};
        const auto updated = editedWorkspace(frozen, programs, edits);
        for (std::size_t i = 0; i < programs.size(); ++i) {
            check();
            const auto& before = programs[i];
            if (std::ranges::none_of(edits, [&](const auto& edit) { return before.files.contains(edit.first.uri); })) continue;
            const auto after = run(*request.programs[i], updated);
            if (auto reason = verifyRename(before, after, edits, request, check)) return {nullptr, std::move(*reason)};
        }
        json::Array documentChanges;
        json::Object annotations;
        for (auto it = edits.begin(); it != edits.end();) {
            const auto file = it->first.uri;
            const auto before = std::ranges::find_if(programs, [&](const auto& program) { return program.files.contains(file); });
            json::Array changes;
            for (; it != edits.end() && it->first.uri == file; ++it) {
                const auto& [site, edit] = *it;
                json::Object change{{"range", before->rangeOf(site)}, {"newText", edit.text}};
                if (edit.confirmation) {
                    const auto annotation = "uncertain-" + std::to_string(annotations.size());
                    const auto& source = before->files.at(site.uri).source;
                    const auto position = source.location(site.begin);
                    const auto label = "Review uncertain reference in " + std::string(source.path()) + ":"
                        + std::to_string(position.line) + ":" + std::to_string(position.column);
                    annotations[annotation] = json::Object{{"label", label}, {"needsConfirmation", true}};
                    change["annotationId"] = annotation;
                }
                changes.push_back(std::move(change));
            }
            const auto version = before->files.at(file).version;
            if (!version) {
                Frontend::SourceManager storage;
                const auto disk = storage.load(*filePath(file));
                if (!disk || disk->bytes() != before->files.at(file).source.bytes())
                    return {nullptr, "A file changed during the rename at " + renamePosition(file, 1, request) + "."};
            }
            documentChanges.push_back(json::Object{{"textDocument", json::Object{{"uri", file},
                {"version", version ? json::Value(*version) : json::Value(nullptr)}}}, {"edits", std::move(changes)}});
        }
        json::Object result{{"documentChanges", std::move(documentChanges)}};
        if (!annotations.empty()) result["changeAnnotations"] = std::move(annotations);
        return {std::move(result)};
    }
} // namespace AOO::LSP