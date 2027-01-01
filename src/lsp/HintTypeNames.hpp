#pragma once

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "AnalysisSession.hpp"

namespace AOO::LSP {
    struct HintTypeNames {
        using ID = Frontend::SemanticTypeID;
        using Site = Frontend::DeclarationSite;
        using Ref = Frontend::DeclarationRef;

        const Boot::AnalysisSession& session;
        const Frontend::FileID file;
        const Frontend::FileScope& scope = session.graph.files.at(file);
        const Frontend::FileNames& resolved = session.resolved.at(file);

        struct Path {
            unsigned tier;
            std::string name;

            static inline std::size_t length(std::string_view text) {
                return std::ranges::count_if(text, [](unsigned char byte) { return (byte & 0xC0) != 0x80; });
            }

            inline auto key() const { return std::tuple{tier, length(name), std::string_view{name}}; }
        };

        inline static void prefer(std::optional<Path>& current, Path candidate) {
            if (!current || candidate.key() < current->key()) current = std::move(candidate);
        }

        std::map<Site, Path> declarations;
        std::map<Site, Path> aliases;

        inline void collect() {
            for (const auto& [symbol, binding] : scope.names) add(binding, {0, word(symbol)});
            for (const auto& [symbol, binding] : scope.imports) add(binding, {0, word(symbol)});
            const auto& current = session.graph.modules[scope.module.index];
            for (const auto& [symbol, binding] : current.names) {
                const auto selected = current.lookupPathStep(symbol, true, true);
                if (const auto* found = std::get_if<Frontend::ModuleBinding>(&selected))
                    add(*found, {1, "module:" + word(symbol)});
            }

            // Settling the shortest spelling of each module once also bounds the
            // work for files with multiple aliases for the same module.
            std::set<std::tuple<std::size_t, std::string, std::size_t>> candidates;
            std::set<std::size_t> visited;
            for (const auto& [symbol, binding] : scope.imports)
                if (const auto* id = std::get_if<Frontend::ModuleID>(&binding))
                    candidates.emplace(Path::length(session.names.text(symbol)), word(symbol), id->index);
            while (!candidates.empty()) {
                const auto [length, prefix, next] = *candidates.begin();
                candidates.erase(candidates.begin());
                if (!visited.insert(next).second) continue;
                const auto& module = session.graph.modules[next];
                const bool own = next == scope.module.index;
                for (const auto& [symbol, binding] : module.names) {
                    const auto selected = module.lookupPathStep(symbol, own);
                    if (const auto* found = std::get_if<Frontend::ModuleBinding>(&selected))
                        add(*found, {2, prefix + ":" + word(symbol)});
                }
                for (const auto& [symbol, child] : module.children) {
                    const auto selected = module.lookupPathStep(symbol, own);
                    const auto* found = std::get_if<Frontend::ModuleBinding>(&selected);
                    if (found && std::holds_alternative<Frontend::ModuleID>(*found)) {
                        auto path = prefix + ":" + word(symbol);
                        candidates.emplace(Path::length(path), std::move(path), child.index);
                    }
                }
            }
        }

        inline std::string spell(ID id, const Frontend::ProgramTypes& types, Frontend::ExprID expression,
                                const Frontend::FunctionInstance* instance) const {
            const auto& table = types.table;
            if (id.index <= Frontend::TypeTable::inferred.index || table.abbreviated(id)) return {};
            std::map<ID, Choices> cache;
            const Frontend::TypeTable::SpellingNames names = [&](ID type, std::optional<std::string_view> rendered) -> std::optional<std::string> {
                auto [it, fresh] = cache.try_emplace(type);
                auto& choices = it->second;
                if (fresh) findNames(type, types, expression, instance, choices);
                const auto& shape = table[type];
                if (!rendered) {
                    if (choices.base) return choices.base->name;
                    if (shape.form == Frontend::TypeForm::Trait && shape.declaration) return qualified(*shape.declaration, shape.name);
                    return {};
                }
                const auto checkedTier = [&](ID part) {
                    const auto found = cache.find(part);
                    return found == cache.end() ? 0u : found->second.tier;
                };
                unsigned tier = choices.base ? choices.base->tier
                    : (shape.form == Frontend::TypeForm::Nominal || shape.form == Frontend::TypeForm::Trait) ? 3 : 0;
                for (auto part : shape.parts) tier = std::max(tier, checkedTier(part));
                for (auto capture : shape.captures) tier = std::max(tier, checkedTier(capture));
                std::optional<Path> best = choices.exact;
                for (const auto& apply : choices.applications) {
                    Path candidate = apply.name;
                    candidate.name += '<';
                    std::string arguments;
                    for (auto arg : apply.arguments) {
                        table.appendSpelling(arguments, table.spelling(arg, false, nullptr, &names));
                        candidate.tier = std::max(candidate.tier, checkedTier(arg));
                    }
                    candidate.name += arguments + '>';
                    prefer(best, std::move(candidate));
                }
                if (best && best->key() <= Path{tier, std::string(*rendered)}.key()) {
                    choices.tier = best->tier;
                    return std::move(best->name);
                }
                choices.tier = tier;
                return {};
            };
            return table.spelling(id, false, nullptr, &names);
        }

        inline std::string spellForEdit(ID id, const Frontend::ProgramTypes& types, std::span<const ID> parameters) const {
            const auto& table = types.table;
            if (id <= Frontend::TypeTable::inferred || table.abbreviated(id)) return {};
            std::set<ID> visited;
            const auto visible = [&](const auto& self, ID type) -> bool {
                if (type <= Frontend::TypeTable::inferred) return false;
                if (!visited.insert(type).second) return true;
                const auto& shape = table[type];
                using Form = Frontend::TypeForm;
                if (shape.form == Form::Parameter) return std::ranges::find(parameters, type) != parameters.end();
                switch (shape.form) {
                    case Form::Nominal: case Form::Trait:
                        if (!shape.declaration || !declarations.contains(*shape.declaration)) return false;
                        break;
                    case Form::TraitSelf: case Form::DependentType:
                    case Form::ValueParameter: case Form::ValueExpression: case Form::Pack: case Form::PackElement:
                    case Form::AliasDeclaration: case Form::TraitImplementation: case Form::Closure: return false;
                    default: break;
                }
                const auto check = [&](ID part) { return self(self, part); };
                return std::ranges::all_of(shape.parts, check) && (!shape.lengthParameter || check(*shape.lengthParameter));
            };
            if (!visible(visible, id)) return {};
            return spell(id, types, Frontend::ExprID{types.files.at(file).expressions.size()}, nullptr);
        }

    private:
        struct Application {
            Path name;
            std::vector<ID> arguments;
        };

        struct Choices {
            std::optional<Path> base, exact;
            std::vector<Application> applications;
            unsigned tier = 0;
        };

        inline std::string qualified(Site site, std::string name) const {
            if (name.contains(':')) return name;
            for (auto module = session.graph.files.at(site.first).module; session.graph.modules[module.index].parent;) {
                const auto& node = session.graph.modules[module.index];
                name = word(*node.name) + ":" + name;
                module = *node.parent;
            }
            return name;
        }

        inline std::string word(Frontend::Symbol symbol) const { return std::string(session.names.text(symbol)); }

        inline const auto& syntax(Site site) const {
            return session.index->files.at(site.first)->ast.decls[site.second].syntax;
        }

        inline Site canonical(Ref ref) const {
            const auto& records = session.index->cImports.recordIdentity;
            if (const auto found = records.find({ref.file, ref.declaration.index}); found != records.end())
                ref = found->second;
            ref = session.graph.blockOwner(ref);
            return {ref.file, ref.declaration.index};
        }

        inline void add(const Frontend::ModuleBinding& binding, Path path) {
            const auto* ref = std::get_if<Ref>(&binding);
            if (!ref) return;
            const auto site = canonical(*ref);
            const auto& node = syntax(site);
            if (!std::holds_alternative<Frontend::TypeDecl>(node) && !std::holds_alternative<Frontend::EnumDecl>(node)
                && !std::holds_alternative<Frontend::AliasDecl>(node) && !std::holds_alternative<Frontend::TraitDecl>(node)) return;
            auto& paths = std::holds_alternative<Frontend::AliasDecl>(node) ? aliases : declarations;
            const auto found = paths.find(site);
            if (found == paths.end()) paths.emplace(site, std::move(path));
            else if (path.key() < found->second.key()) found->second = std::move(path);
        }

        inline static std::optional<ID> boundAlias(const Frontend::ProgramTypes& types, Frontend::SourceRange at,
                                                  const Frontend::FunctionInstance* instance) {
            if (instance && instance->source.file == at.file) {
                const auto found = std::ranges::find(instance->declarations, at, &Frontend::TypedBinding::site);
                if (found != instance->declarations.end()) return found->type;
            }
            const auto file = types.files.find(at.file);
            if (file == types.files.end()) return {};
            const auto found = std::ranges::find(file->second.declarations, at, &Frontend::TypedBinding::site);
            return found == file->second.declarations.end() ? std::nullopt : std::optional{found->type};
        }

        inline static const Frontend::TypeAliasPattern* pattern(Site site, const Frontend::ProgramTypes& types,
                                                               const Frontend::FunctionInstance* instance) {
            if (instance && instance->source.file == site.first) {
                const auto found = instance->typeAliasPatterns.find(site.second);
                if (found != instance->typeAliasPatterns.end()) return &found->second;
            }
            const auto file = types.files.find(site.first);
            if (file == types.files.end()) return nullptr;
            const auto found = file->second.typeAliasPatterns.find(site.second);
            return found == file->second.typeAliasPatterns.end() ? nullptr : &found->second;
        }

        inline static bool match(ID written, ID actual, const Frontend::TypeTable& table,
                                 const std::vector<ID>& parameters, std::vector<ID>& arguments) {
            if (const auto param = std::ranges::find(parameters, written); param != parameters.end()) {
                auto& argument = arguments[param - parameters.begin()];
                if (argument == Frontend::TypeTable::deferred) argument = actual;
                return actual == argument;
            }
            const auto& a = table[written];
            const auto& b = table[actual];
            if (a.form != b.form || a.declaration != b.declaration || a.parts.size() != b.parts.size()
                || a.captures.size() != b.captures.size()) return false;
            if (written != actual) {
                auto left = a, right = b;
                left.parts.clear(); right.parts.clear();
                left.captures.clear(); right.captures.clear();
                if (left != right) return false;
            }
            for (std::size_t i = 0; i < a.parts.size(); ++i)
                if (!match(a.parts[i], b.parts[i], table, parameters, arguments)) return false;
            for (std::size_t i = 0; i < a.captures.size(); ++i)
                if (!match(a.captures[i], b.captures[i], table, parameters, arguments)) return false;
            return true;
        }

        inline void considerAlias(Site site, ID type, const Frontend::ProgramTypes& types, const Path& path,
                                  const Frontend::FunctionInstance* instance, Choices& choices) const {
            const auto& alias = std::get<Frontend::AliasDecl>(syntax(site));
            if (!alias.name) return;
            if (alias.parameters) {
                if (const auto* form = pattern(site, types, instance)) {
                    std::vector<ID> arguments(form->parameters.size(), Frontend::TypeTable::deferred);
                    if (match(form->target, type, types.table, form->parameters, arguments)
                        && std::ranges::all_of(arguments, [&](ID arg) { return arg.index > Frontend::TypeTable::inferred.index && arg != type; }))
                        choices.applications.push_back({path, std::move(arguments)});
                }
                return;
            }
            const auto actual = boundAlias(types, alias.name->at.source, instance);
            if (!actual || actual->index <= Frontend::TypeTable::inferred.index) return;
            if (*actual == type) prefer(choices.exact, path);
            const auto& name = types.table[*actual];
            const auto& target = types.table[type];
            if (name.declaration && name.parts.empty() && target.declaration == name.declaration && name.form == target.form)
                prefer(choices.base, path);
        }

        inline void findNames(ID type, const Frontend::ProgramTypes& types, Frontend::ExprID expression,
                              const Frontend::FunctionInstance* instance, Choices& choices) const {
            const auto& target = types.table[type];
            if ((target.form == Frontend::TypeForm::Nominal || target.form == Frontend::TypeForm::Trait) && target.declaration) {
                if (const auto found = declarations.find(*target.declaration); found != declarations.end()) choices.base = found->second;
            }
            for (const auto& [site, path] : aliases) considerAlias(site, type, types, path, nullptr, choices);
            if (const auto scope = resolved.expressionAliasScopes.find(expression.index); scope != resolved.expressionAliasScopes.end()) {
                for (auto i = std::optional{scope->second}; i; i = resolved.localAliases[*i].parent) {
                    const auto& alias = resolved.localAliases[*i];
                    const Site site{alias.declaration.file, alias.declaration.declaration.index};
                    considerAlias(site, type, types, {0, word(alias.name)}, instance, choices);
                }
            }
        }
    };
} // namespace AOO::LSP