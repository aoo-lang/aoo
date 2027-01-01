#pragma once

#include <algorithm>
#include <charconv>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "Navigation.hpp"

namespace AOO::LSP {
    using CleanupHovers = std::map<std::size_t, Navigation::Hover>;

    class DestructionHovers {
        using ID = Frontend::SemanticTypeID;
        using Range = Frontend::SourceRange;
        using Kind = Frontend::MIR::CleanupKind;
        using Parts = decltype(Frontend::MIR::Cleanup::parts);
        using Program = Frontend::MIR::Program;
        using Types = Frontend::TypeTable;

        const Boot::AnalysisSession& session;
        const Boot::AnalysisSession::Syntax& syntax;
        std::set<Range> loops;
        struct Row {
            struct Pack {
                std::string name;
                std::string type;
            };
            Range binding;
            std::string name;
            std::string type;
            std::string written;
            bool symbolic;
            bool varied = false;
            bool parameter = false;
            std::optional<Pack> pack;

            inline bool sameName(const Row& other) const { return binding == other.binding && name == other.name; }
            inline void merge(const Row& other) {
                if (other.symbolic && !symbolic) *this = other;
                else if (!symbolic && !other.symbolic && type != other.type) varied = true;
            }
            inline std::string display(bool wholePack) const {
                if (wholePack) return "~" + pack->name + ";" + (pack->type.empty() ? "" : " // " + pack->type);
                const auto& description = varied || type.empty() ? written : type;
                return "~" + name + ";" + (description.empty() ? "" : " // " + description);
            }
        };
        struct Group {
            std::vector<Row> rows;
            std::set<Range> partialPacks;

            inline void append(const Group& added) {
                partialPacks.insert(added.partialPacks.begin(), added.partialPacks.end());
                // Keep an added row before its next known neighbor in destruction order.
                auto next = rows.size();
                for (const auto& row : added.rows | std::views::reverse) {
                    const auto found = std::ranges::find_if(rows, [&](const auto& prior) { return prior.sameName(row); });
                    if (found == rows.end()) {
                        if (row.parameter) {
                            const auto earlier = std::ranges::find_if(rows.begin(), rows.begin() + next, [&](const auto& prior) {
                                return prior.parameter && prior.binding.begin < row.binding.begin;
                            });
                            next = earlier - rows.begin();
                        }
                        rows.insert(rows.begin() + next, row);
                    } else {
                        found->merge(row);
                        next = found - rows.begin();
                    }
                }
            }
        };
        struct Rows {
            Group ordinary;
            Group loopEnd;
        };
        std::map<Range, Rows> hovers;

        inline std::string_view text(Range token) const {
            return syntax.source.bytes().substr(token.begin, token.end - token.begin);
        }

        inline std::string typeText(const Frontend::AST& ast, std::optional<Frontend::TypeID> type) const {
            if (!type) return {};
            const auto& written = ast.types[type->index];
            if (std::holds_alternative<Frontend::BuiltinType>(written.syntax) && text(written.source) == "auto") return {};
            return std::string(text(written.source));
        }

        inline std::string receiverType(ID id, const Types& types) const {
            const auto& shape = types[types.valueType(id)];
            if (shape.form != Frontend::TypeForm::Nominal || !shape.declaration || shape.parts.empty()) return {};
            const auto [file, index] = *shape.declaration;
            const auto& ast = session.index->files.at(file)->ast;
            const auto& syntax = ast.decls[index].syntax;
            const auto* record = std::get_if<Frontend::TypeDecl>(&syntax);
            const auto* enumeration = std::get_if<Frontend::EnumDecl>(&syntax);
            if (!record && !enumeration) return {};
            const auto& params = record ? record->parameters : enumeration->parameters;
            if (!params) return {};
            std::string arguments;
            for (const auto& parameter : params->items) {
                if (!parameter.name) return {};
                if (!arguments.empty()) arguments += ", ";
                if (parameter.pack) arguments += "...";
                arguments += session.names.text(parameter.name->symbol);
            }
            return shape.name + "<" + arguments + ">";
        }

        inline Range anchor(const Frontend::MIR::CleanupSite& site) const {
            const auto at = site.range;
            const auto& tokens = syntax.lexed.tokens;
            const auto first = std::ranges::lower_bound(tokens, at.begin, {}, [](const auto& token) { return token.range.begin; });
            if (site.kind == Kind::Arrow) {
                if (first != tokens.end() && text(first->range) == "=>") return first->range;
                if (first != tokens.begin() && text(std::prev(first)->range) == "=>") return std::prev(first)->range;
                return {};
            }
            if (site.kind == Kind::Return || site.kind == Kind::Break || site.kind == Kind::Continue || site.kind == Kind::Handler)
                return first != tokens.end() ? first->range : Range{};
            const auto last = std::ranges::lower_bound(tokens, at.end, {}, [](const auto& token) { return token.range.begin; });
            if (last == tokens.begin()) return {};
            const auto end = std::prev(last)->range;
            return at.begin <= end.begin && end.end <= at.end ? end : Range{};
        }

        static inline Parts childParts(const Parts& parts, std::string_view member, bool& live) {
            Parts children;
            for (const auto& [path, state] : parts) if (!path.empty() && path.front() == member) {
                if (path.size() == 1) live = state;
                else children.emplace_back(std::vector<std::string>(path.begin() + 1, path.end()), state);
            }
            return children;
        }

        struct Format {
            const Program& program;
            const Types& types;
            bool symbolic;
            std::map<ID, bool> nontrivial;

            inline bool needed(ID id) {
                id = types.valueType(id);
                auto [entry, fresh] = nontrivial.try_emplace(id, false);
                if (!fresh) return entry->second;
                const auto& shape = types[id];
                using Form = Frontend::TypeForm;
                switch (shape.form) {
                    case Form::Parameter: case Form::DependentType: case Form::TraitSelf:
                    case Form::PackElement: case Form::Deferred: entry->second = symbolic; break;
                    case Form::Function: case Form::Iterator: entry->second = true; break;
                    case Form::Nullable: entry->second = needed(shape.parts.front()); break;
                    case Form::Array: entry->second = shape.length != 0 && needed(shape.parts.front()); break;
                    case Form::Closure: entry->second = std::ranges::any_of(shape.captures, [&](ID part) { return needed(part); }); break;
                    case Form::Nominal:
                        if (const auto record = program.records.find(id); record != program.records.end())
                            entry->second = record->second.destructor
                                || std::ranges::any_of(record->second.fields, [&](const auto& field) { return needed(field.type); })
                                || std::ranges::any_of(record->second.variants, [&](const auto& variant) { return needed(variant.payload); });
                        break;
                    default: break;
                }
                return entry->second;
            }

            inline std::string typeName(ID id) const {
                bool known = true;
                const Types::SpellingNames check = [&](ID part, std::optional<std::string_view>) -> std::optional<std::string> {
                    if (part <= Types::inferred) known = false;
                    return {};
                };
                auto written = types.spelling(id, false, nullptr, &check);
                if (!known || written.contains("<dependent>")) return {};
                return written;
            }

            inline void append(std::vector<Row>& rows, ID id, const Row& row, bool live, const Parts& parts) {
                if ((!live && parts.empty()) || !needed(id)) return;
                const auto record = program.records.find(types.valueType(id));
                const auto& shape = types[types.valueType(id)];
                const bool complete = live && std::ranges::all_of(parts, [](const auto& part) { return part.second; });
                if (!complete && record != program.records.end() && !record->second.tag) {
                    for (const auto& field : record->second.fields | std::views::reverse) {
                        const auto step = "." + field.name;
                        auto present = live;
                        const auto nested = childParts(parts, step, present);
                        append(rows, field.type, {row.binding, row.name + step, {}, {}, row.symbolic}, present, nested);
                    }
                    return;
                }
                if (!complete && shape.form == Frontend::TypeForm::Array && shape.length) {
                    std::map<std::uint64_t, std::string_view> spans{{0, {}}, {*shape.length, {}}};
                    for (const auto& [path, state] : parts) {
                        if (path.empty() || !path.front().starts_with('[')) continue;
                        const std::string_view step = path.front();
                        const auto end = step.find(']');
                        if (end == step.npos) continue;
                        std::uint64_t begin = 0, count = 1;
                        if (std::from_chars(step.data() + 1, step.data() + end, begin).ec != std::errc{}) continue;
                        if (end + 2 < step.size() && std::from_chars(step.data() + end + 2, step.data() + step.size(), count).ec != std::errc{}) continue;
                        if (begin >= *shape.length || count > *shape.length - begin) continue;
                        spans[begin] = step;
                        spans.try_emplace(begin + count);
                    }
                    for (auto hi = spans.rbegin(); std::next(hi) != spans.rend(); ++hi) {
                        const auto lo = std::next(hi);
                        const auto index = std::to_string(lo->first);
                        const auto suffix = hi->first - lo->first == 1 ? index : index + ".." + std::to_string(hi->first);
                        auto present = live;
                        const auto nested = childParts(parts, lo->second, present);
                        append(rows, shape.parts.front(), {row.binding, row.name + "[" + suffix + "]", {}, {}, row.symbolic}, present, nested);
                    }
                    return;
                }
                if (!complete && !live) return;
                auto rendered = row;
                if (rendered.type.empty()) rendered.type = typeName(id);
                rows.push_back(std::move(rendered));
            }
        };

    public:
        inline DestructionHovers(const Boot::AnalysisSession& session, const Boot::AnalysisSession::Syntax& syntax) :
            session(session), syntax(syntax) {}

        inline CleanupHovers collect(const Navigation& base, llvm::function_ref<void()> check) {
            const auto file = syntax.source.id();
            const auto& ast = session.index->files.at(file)->ast;
            std::map<Range, Frontend::TypeID> written;
            for (const auto& decl : ast.decls) if (const auto* variables = std::get_if<Frontend::VariableDecl>(&decl.syntax))
                for (const auto& variable : variables->declarators) if (variable.name) written.emplace(variable.name->at.source, variables->type);
            const auto recordHead = [&](const auto& head) {
                if (head.name && head.type) written.emplace(head.name->at.source, *head.type);
            };
            for (const auto& expr : ast.exprs) {
                if (const auto* branch = std::get_if<Frontend::IfExpr>(&expr.syntax)) recordHead(branch->head);
                if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&expr.syntax))
                    for (const auto& capture : lambda->captures.items) recordHead(capture);
            }
            for (const auto& stmt : ast.stmts) {
                if (const auto* branch = std::get_if<Frontend::IfStmt>(&stmt.syntax)) recordHead(branch->head);
                const auto* loop = std::get_if<Frontend::ForStmt>(&stmt.syntax);
                if (!loop || !loop->head) continue;
                if (const auto* head = std::get_if<Frontend::ConditionHead>(&*loop->head)) recordHead(*head);
                if (const auto* head = std::get_if<Frontend::IteratorFor>(&*loop->head)) recordHead(*head);
            }
            for (const auto& stmt : ast.stmts) if (const auto* loop = std::get_if<Frontend::ForStmt>(&stmt.syntax))
                loops.insert(anchor({ast.stmts[loop->body.index].source, Kind::Iteration}));
            const auto add = [&](const Program& program, const Types& types, bool definition) {
                Format format{program, types, definition};
                for (const auto& fn : program.functions) {
                    if (fn.source.file != file || fn.cleanups.empty()) continue;
                    if (check) check();
                    const auto& declaration = ast.decls[fn.source.declaration.index].syntax;
                    const auto* function = std::get_if<Frontend::FunctionDecl>(&declaration);
                    const auto* operation = std::get_if<Frontend::OperatorDecl>(&declaration);
                    const auto* parameters = fn.lambda ? &std::get<Frontend::LambdaExpr>(ast.exprs[fn.lambda->index].syntax).parameters
                        : function ? &function->parameters : operation ? &operation->parameters : nullptr;
                    std::map<Range, const Frontend::Parameter*> parametersByName;
                    bool packed = false;
                    if (parameters) for (const auto& parameter : parameters->items) if (parameter.name) {
                        parametersByName.emplace(parameter.name->at.source, &parameter);
                        packed |= parameter.pack && parameter.transfer;
                    }
                    const auto writtenParameter = [&](Range at) -> const Frontend::Parameter* {
                        const auto found = parametersByName.find(at);
                        return found == parametersByName.end() ? nullptr : found->second;
                    };
                    using PackExit = std::tuple<Range, Kind, Range>;
                    const auto packExit = [](const auto& cleanup, Range binding) -> PackExit {
                        return {cleanup.site.range, cleanup.site.kind, binding};
                    };
                    std::map<Range, std::size_t> sizes;
                    std::map<PackExit, std::set<Frontend::MIR::LocalID>> complete;
                    if (packed) {
                        for (const auto& local : fn.locals) {
                            const auto* parameter = local.parameter ? writtenParameter(local.at) : nullptr;
                            if (parameter && parameter->pack && local.owned) ++sizes[local.at];
                        }
                        for (const auto& cleanup : fn.cleanups) {
                            const auto& local = fn.locals[cleanup.place.local];
                            if (sizes.contains(local.at) && cleanup.place.path.empty() && cleanup.root
                                && std::ranges::all_of(cleanup.parts, [](const auto& part) { return part.second; }))
                                complete[packExit(cleanup, local.at)].insert(cleanup.place.local);
                        }
                    }
                    std::map<Range, Rows> localHovers;
                    std::map<Range, Group> exits;
                    for (const auto& cleanup : fn.cleanups) {
                        const auto range = anchor(cleanup.site);
                        if (range.end <= range.begin) continue;
                        const auto& local = fn.locals[cleanup.place.local];
                        auto name = local.name;
                        for (const auto& step : cleanup.place.path) name += "." + step.member;
                        Row row{local.at, std::move(name), {}, {}, definition, false, local.parameter};
                        bool partialPack = false;
                        if (sizes.contains(local.at)) {
                            const auto found = complete.find(packExit(cleanup, local.at));
                            partialPack = found == complete.end() || found->second.size() != sizes.at(local.at);
                        }
                        if (cleanup.place.path.empty()) {
                            if (const auto* parameter = writtenParameter(local.at)) {
                                if (parameter->pack) {
                                    if (!partialPack) {
                                        auto element = typeText(ast, parameter->type);
                                        if (!element.empty()) element += "...";
                                        row.pack = Row::Pack{std::string(session.names.text(parameter->name->symbol)), std::move(element)};
                                    }
                                } else row.written = typeText(ast, parameter->type);
                            } else if (const auto found = written.find(local.at); found != written.end()) row.written = typeText(ast, found->second);
                            if (local.destructorRunning || (local.parameter && local.name == "self"))
                                row.type = receiverType(cleanup.place.type, types);
                        }
                        std::vector<Row> rows;
                        format.append(rows, cleanup.place.type, row, cleanup.root, cleanup.parts);
                        auto& destination = localHovers[range];
                        auto& group = cleanup.site.kind == Kind::LoopEnd ? destination.loopEnd : destination.ordinary;
                        const auto addRows = [&](Group& group) {
                            if (partialPack) group.partialPacks.insert(local.at);
                            for (const auto& row : rows)
                                if (std::ranges::none_of(group.rows, [&](const auto& prior) { return prior.sameName(row); }))
                                    group.rows.push_back(row);
                        };
                        addRows(group);
                        if (cleanup.site.kind == Kind::LoopEnd && !fn.cleanupPaths.empty()) addRows(exits[range]);
                        if (cleanup.site.kind == Kind::Handler) {
                            const auto& tokens = syntax.lexed.tokens;
                            const auto it = std::ranges::lower_bound(tokens, range.begin, {}, [](const auto& token) { return token.range.begin; });
                            if (it != tokens.begin() && text(std::prev(it)->range) == "else")
                                addRows(localHovers[std::prev(it)->range].ordinary);
                        }
                    }
                    for (const auto& [from, to] : fn.cleanupPaths) {
                        const auto exit = exits.find(anchor(to));
                        if (exit != exits.end()) localHovers[anchor(from)].ordinary.append(exit->second);
                    }
                    for (const auto& [range, rows] : localHovers) {
                        hovers[range].ordinary.append(rows.ordinary);
                        hovers[range].loopEnd.append(rows.loopEnd);
                    }
                }
            };
            if (session.genericDefinitions) add(session.definitionMIR, session.genericDefinitions->types.table, true);
            add(session.mir, session.types.table, false);
            CleanupHovers result;
            for (const auto& [at, rows] : hovers) {
                if (rows.ordinary.rows.empty() && rows.loopEnd.rows.empty()) continue;
                const auto existing = base.hovers.find(at.begin);
                auto value = existing == base.hovers.end() ? Navigation::Hover{at, {}, {}} : existing->second;
                auto& details = value.details;
                const auto append = [&](std::string_view title, const Group& group) {
                    if (group.rows.empty()) return;
                    if (!details.empty()) details += "\n\n";
                    if (!title.empty()) details += std::string(title) + "\n";
                    bool first = true;
                    std::set<Range> packs;
                    for (const auto& row : group.rows) {
                        const bool wholePack = row.pack && !group.partialPacks.contains(row.binding);
                        if (wholePack && !packs.insert(row.binding).second) continue;
                        if (!std::exchange(first, false)) details += '\n';
                        details += row.display(wholePack);
                    }
                };
                append(loops.contains(at) ? "// After each iteration" : "// Destruction", rows.ordinary);
                append("// At loop exit", rows.loopEnd);
                result.emplace(at.begin, std::move(value));
            }
            return result;
        }
    };
} // namespace AOO::LSP