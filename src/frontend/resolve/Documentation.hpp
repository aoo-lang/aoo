#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "NameIndex.hpp"
#include "syntax/lexer.hpp"

namespace AOO::Frontend {
    struct Documentation {
        using Site = std::pair<FileID, std::size_t>;

        struct Link {
            std::size_t begin, end;
            std::optional<SourceRange> target;
        };

        struct Text {
            std::string markdown;
            std::vector<Link> links;
        };

        std::map<Site, Site> canonical;
        std::map<Site, std::vector<Text>> paragraphs;
        std::vector<Diagnostic> diagnostics;
        std::map<FileID, std::set<Symbol, SymbolOrder>> importedNames;
        std::map<SourceRange, SourceRange> referenceSites;
        std::map<SourceRange, SourceRange> referenceImports;
        std::map<SourceRange, ImportedName> referenceQualifiedNames;

        inline Site key(SourceRange name) const {
            Site site{name.file, name.begin};
            const auto it = canonical.find(site);
            return it == canonical.end() ? site : it->second;
        }
    };

    // Keep comments separate from the syntax and the name uses of the program.
    // In particular a link must never introduce an import or intern a new symbol.
    struct DocumentationResolver {
        Documentation& docs;
        const NameIndex& index;
        const std::map<FileID, FileNames>& resolved;
        const Interner& names;

        inline DocumentationResolver(Documentation& docs, const NameIndex& index, const std::map<FileID, FileNames>& resolved, const Interner& names) :
            docs(docs), index(index), resolved(resolved), names(names) {
            for (const auto& [file, input] : index.files) {
                const auto& ast = input->ast;
                if (!ast.module || index.cImports.translatedFiles.contains(file)) continue;
                auto id = index.graph.files.at(file).module;
                for (auto it = ast.module->segments.rbegin(); it != ast.module->segments.rend(); ++it) {
                    const auto at = it->at.source;
                    if (it == ast.module->segments.rbegin()) {
                        const auto first = modules.try_emplace(id.index, at).first->second;
                        docs.canonical.emplace(site(at), site(first));
                    }
                    else prefixes.try_emplace(id.index, at);
                    auto parent = index.graph.modules[id.index].parent;
                    if (!parent) break;
                    id = *parent;
                }
            }
            for (const auto& [key, table] : index.members) {
                if (table.blocks.size() < 2) continue;
                auto first = location(table.blocks.front());
                if (!first) continue;
                for (auto ref : table.blocks)
                    if (auto at = location(ref)) docs.canonical.emplace(site(*at), site(*first));
            }
        }

        inline void collect(const SourceFile& source, const LexResult& lexed) {
            if (lexed.documentation.empty()) return;
            const auto& ast = index.files.at(source.id())->ast;
            std::map<std::size_t, Declaration> starts;
            if (ast.module && !ast.module->segments.empty())
                starts[ast.module->at.source.begin].names.push_back(ast.module->segments.back().at.source);
            for (auto id : ast.declarations) declare(starts, ast, id, {});
            auto token = lexed.tokens.begin();
            std::map<std::size_t, std::vector<SourceRange>> groups;
            for (auto at : lexed.documentation) {
                while (token != lexed.tokens.end() && token->range.begin < at.begin) ++token;
                const bool trailing = token != lexed.tokens.begin()
                    && source.lineIndex(std::prev(token)->range.end) == source.lineIndex(at.begin);
                if (trailing || token == lexed.tokens.end() || !starts.contains(token->range.begin))
                    warn(at, "doc.unattached", "This documentation comment does not document a declaration.");
                else groups[token->range.begin].push_back(at);
            }
            for (const auto& [start, lines] : groups) {
                const auto& declaration = starts.at(start);
                auto text = parse(source, lines, declaration);
                for (auto at : declaration.names) docs.paragraphs[docs.key(at)].push_back(text);
            }
        }

    private:
        using Site = Documentation::Site;
        std::map<std::size_t, SourceRange> modules, prefixes;

        struct Declaration {
            std::vector<SourceRange> names;
            SymbolTable<SourceRange> parameters;
            SymbolTable<TypeID> parameterTypes;
            std::optional<DeclarationRef> owner;
        };

        static inline Site site(SourceRange at) { return {at.file, at.begin}; }

        inline void warn(SourceRange at, std::string code, std::string message) {
            docs.diagnostics.push_back({std::move(code), std::move(message), at, {}, DiagnosticSeverity::Warning});
        }

        inline const DeclSyntax& syntax(DeclarationRef ref) const {
            return index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax;
        }

        inline std::optional<SourceRange> location(const ModuleBinding& binding) const {
            if (const auto* id = std::get_if<ModuleID>(&binding)) {
                if (auto it = modules.find(id->index); it != modules.end()) return it->second;
                if (auto it = prefixes.find(id->index); it != prefixes.end()) return it->second;
            }
            if (const auto* ref = std::get_if<DeclarationRef>(&binding)) {
                const auto& decl = syntax(*ref);
                if (const auto* vars = std::get_if<VariableDecl>(&decl)) {
                    const auto& name = vars->declarators.at(ref->declarator).name;
                    if (name) return name->at.source;
                }
                return std::visit([](const auto& node) -> std::optional<SourceRange> {
                    if constexpr (requires { node.name; })
                        if (node.name) return node.name->at.source;
                    return {};
                },
                    decl);
            }
            return {};
        }

        inline void declare(std::map<std::size_t, Declaration>& starts, const AST& ast, DeclID id, Declaration context) {
            const auto start = ast.decls[id.index].source.begin;
            if (auto* wrapper = std::get_if<ExportDecl>(&ast.decls[id.index].syntax)) id = wrapper->declaration;
            if (auto* wrapper = std::get_if<TopLevelVisibilityDecl>(&ast.decls[id.index].syntax)) id = wrapper->declaration;
            if (auto* wrapper = std::get_if<MemberDecl>(&ast.decls[id.index].syntax)) id = wrapper->declaration;
            const auto& node = ast.decls[id.index];
            context.names.clear();
            auto add = [&](const auto& name) {
                if (name) context.names.push_back(name->at.source);
            };
            auto parameters = [&](const auto& list) {
                for (const auto& param : list.items) {
                    if (!param.name) continue;
                    context.parameters.insert_or_assign(param.name->symbol, param.name->at.source);
                    if constexpr (requires { param.type; }) {
                        if (param.type) context.parameterTypes.insert_or_assign(param.name->symbol, *param.type);
                    }
                    else if (param.constraint) context.parameterTypes.insert_or_assign(param.name->symbol, *param.constraint);
                }
            };
            const auto ref = DeclarationRef{ast.file, id};
            std::visit([&](const auto& decl) {
                if constexpr (requires { decl.name; }) add(decl.name);
                if constexpr (requires { decl.parameters.items; }) {
                    parameters(decl.parameters);
                    if (decl.comptimeParameters) parameters(*decl.comptimeParameters);
                }
                else if constexpr (requires { decl.parameters; }) {
                    if (decl.parameters) parameters(*decl.parameters);
                }
                if constexpr (requires { decl.body.members; }) {
                    if constexpr (requires { decl.name; }) {
                        context.owner = index.graph.blockOwner(ref);
                    }
                    else {
                        context.names.push_back(node.source);
                        if (decl.target) context.owner = typeDeclaration(ast.file, *decl.target);
                    }
                    if constexpr (requires { decl.body.variants; }) {
                        for (const auto& item : decl.body.variants) {
                            const auto* variant = std::get_if<Variant>(&item);
                            if (!variant || !variant->name) continue;
                            auto& entry = starts[variant->at.source.begin];
                            entry = context;
                            entry.names = {variant->name->at.source};
                        }
                    }
                    for (auto member : decl.body.members) declare(starts, ast, member, context);
                }
            },
                node.syntax);
            if (const auto* vars = std::get_if<VariableDecl>(&node.syntax))
                for (const auto& var : vars->declarators) {
                    add(var.name);
                    if (var.comptimeParameters) parameters(*var.comptimeParameters);
                }
            if (const auto* fields = std::get_if<FieldDecl>(&node.syntax))
                for (const auto& field : fields->fields) add(field.name);
            if (std::holds_alternative<OperatorDecl>(node.syntax)) context.names.push_back(node.source);
            if (const auto* dtor = std::get_if<DestructorDecl>(&node.syntax)) add(dtor->receiver);
            if (!context.names.empty()) starts.emplace(start, std::move(context));
        }

        inline std::optional<DeclarationRef> typeDeclaration(FileID file, TypeID id) const {
            const auto& ast = index.files.at(file)->ast;
            const auto& syntax = ast.types[id.index].syntax;
            if (const auto* qualifier = std::get_if<QualifierType>(&syntax); qualifier && names.text(qualifier->qualifier) == "!") {
                if (const auto* inner = std::get_if<TypeID>(&qualifier->type)) return typeDeclaration(file, *inner);
            }
            const auto& result = resolved.at(file);
            const auto& uses = result.types[id.index];
            if (uses.empty()) return {};
            const auto& target = result.uses[uses.back()].target;
            if (!target.identity) return {};
            if (const auto* ref = std::get_if<DeclarationRef>(&*target.identity)) return *ref;
            return {};
        }

        static inline std::string_view operatorSpelling(std::string_view word) {
            if (!word.starts_with("op")) return {};
            word.remove_prefix(2);
            const auto start = word.find_first_not_of(" \t");
            if (start == word.npos) return {};
            word.remove_prefix(start);
            if (start && (word == "if" || word == "in" || word == "in!")) return word;
            constexpr std::string_view symbols[] = {"+", "-", "*", "/", "%", "++", "--", "<<", ">>", "|", "&", "^", "!", "==", "<", ">", "[]", "[]!", "[..]", "[..]!", ".."};
            if (std::ranges::find(symbols, word) != std::end(symbols)) return word;
            return {};
        }

        inline std::optional<SourceRange> member(DeclarationRef ref, std::string_view word, const Declaration& context) const {
            const auto op = operatorSpelling(word);
            const auto name = names.find(op.empty() ? word : op);
            if (!name) return {};
            auto lookup = [&](const NameIndex::TypeMembers& table, bool inside) -> std::optional<SourceRange> {
                if (!op.empty()) {
                    for (auto item : table.operators) {
                        const auto& node = index.files.at(item.file)->ast.decls[item.declaration.index];
                        const auto& operation = std::get<OperatorDecl>(node.syntax).operation;
                        if (!operation.conversion && operation.spelling == name) return node.source;
                    }
                    return {};
                }
                const auto item = table.names.find(*name);
                if (item == table.names.end()) return {};
                if (item->second.kind != "variant" && !inside && !table.fieldVisible(*name, context.names.front(), names)) return {};
                return item->second.binding;
            };
            std::set<Site> visited;
            while (visited.emplace(ref.file, ref.declaration.index).second) {
                const auto& decl = syntax(ref);
                if (const auto* trait = std::get_if<TraitDecl>(&decl)) {
                    NameIndex::TypeMembers members;
                    NameIndex::addMembers(members, index.files.at(ref.file)->ast, trait->body.members);
                    return lookup(members, true);
                }
                if (std::holds_alternative<AliasDecl>(decl) || std::holds_alternative<VariableDecl>(decl)) {
                    const auto* alias = std::get_if<AliasDecl>(&decl);
                    const auto type = alias ? alias->target : std::get<VariableDecl>(decl).type;
                    const auto target = typeDeclaration(ref.file, type);
                    if (!target) return {};
                    ref = *target;
                    continue;
                }
                const auto it = index.members.find({ref.file, ref.declaration.index});
                if (it == index.members.end()) return {};
                return lookup(it->second, context.owner == ref);
            }
            return {};
        }

        inline std::optional<SourceRange> resolve(const Declaration& declaration, SourceRange at, std::string_view path,
            std::optional<Symbol>& imported, std::vector<std::pair<SourceRange, SourceRange>>& references,
            std::optional<std::pair<SourceRange, SourceRange>>& import,
            std::vector<std::pair<SourceRange, ImportedName>>& qualified) const {
            const auto& scope = index.graph.files.at(at.file);
            const auto original = path;
            std::optional<ModuleBinding> target;
            bool declarationOnly = false;
            if (path.starts_with("module:")) {
                target = scope.module;
                declarationOnly = true;
                path.remove_prefix(std::string_view("module:").size());
            }
            while (!path.empty()) {
                const auto colon = path.find(':');
                const auto word = path.substr(0, colon);
                const bool last = colon == path.npos;
                const auto begin = at.begin + static_cast<std::size_t>(path.data() - original.data());
                const SourceRange site{at.file, begin, begin + word.size()};
                const auto record = [&](std::optional<SourceRange> found) {
                    if (found && word != "self") references.emplace_back(site, *found);
                    return found;
                };
                if (last && target) {
                    if (const auto* ref = std::get_if<DeclarationRef>(&*target)) return record(member(*ref, word, declaration));
                }
                auto symbol = names.find(word);
                if (!symbol) return {};
                const auto name = *symbol;
                if (!target) {
                    if (word == "self" && declaration.owner && !last) target = *declaration.owner;
                    else if (auto it = declaration.parameters.find(name); it != declaration.parameters.end()) {
                        if (last) return record(it->second);
                        auto type = declaration.parameterTypes.find(name);
                        if (type == declaration.parameterTypes.end()) return {};
                        auto ref = typeDeclaration(at.file, type->second);
                        if (!ref) return {};
                        target = *ref;
                        references.emplace_back(site, it->second);
                        path.remove_prefix(colon + 1);
                        continue;
                    }
                    else if (auto it = scope.imports.find(name); it != scope.imports.end()) {
                        target = it->second;
                        imported = name;
                        if (const auto found = scope.importSites.find(name); found != scope.importSites.end())
                            import.emplace(site, found->second);
                    }
                    else if (auto it = scope.names.find(name); it != scope.names.end()) target = it->second;
                    else if (!scope.invalidImports.contains(name)) {
                        const auto& roots = index.graph.modules.front().children;
                        if (auto it = roots.find(name); it != roots.end()) target = it->second;
                    }
                }
                else if (const auto* id = std::get_if<ModuleID>(&*target)) {
                    const auto& module = index.graph.modules[id->index];
                    auto step = module.lookupPathStep(name, *id == scope.module, declarationOnly);
                    declarationOnly = false;
                    const auto* binding = std::get_if<ModuleBinding>(&step);
                    if (!binding) return {};
                    if (module.reexportOrigins.contains(name)) qualified.emplace_back(site, ImportedName{*id, name});
                    target = *binding;
                }
                else return {};
                if (!target) return {};
                auto found = record(location(*target));
                if (last) return found;
                path.remove_prefix(colon + 1);
            }
            return {};
        }

        static inline bool isPath(std::string_view text) {
            for (std::size_t i = 0; i < text.size();) {
                if (i && !operatorSpelling(text.substr(i)).empty()) return true;
                const auto end = detail::identifierEnd(text, i);
                if (end == i) return false;
                if (end == text.size()) return true;
                if (text[end] != ':') return false;
                i = end + 1;
            }
            return false;
        }

        // Markdown indentation uses tab stops, but link ranges use source bytes.
        struct Indent {
            std::size_t offset = 0, column = 0;

            inline void skip(std::string_view line, std::size_t limit = std::string_view::npos) {
                while (offset < line.size() && column < limit) {
                    if (line[offset] == ' ') ++column;
                    else if (line[offset] == '\t') column += 4 - column % 4;
                    else break;
                    ++offset;
                }
            }
        };

        static inline std::size_t listMarker(std::string_view line) {
            if (line.empty()) return 0;
            std::size_t width = 1;
            if (line.front() != '-' && line.front() != '+' && line.front() != '*') {
                const auto digits = line.find_first_not_of("0123456789");
                if (!digits || digits > 9 || (line[digits] != '.' && line[digits] != ')')) return 0;
                width += digits;
            }
            if (width < line.size() && line[width] != ' ' && line[width] != '\t') return 0;
            return width;
        }

        inline Documentation::Text parse(const SourceFile& source, const std::vector<SourceRange>& lines, const Declaration& declaration) {
            Documentation::Text text;
            std::string_view fence;
            std::size_t span = 0;
            auto content = [&](SourceRange at) {
                auto line = source.bytes().substr(at.begin + 3, at.end - at.begin - 3);
                if (line.starts_with(' ')) line.remove_prefix(1);
                return line;
            };
            std::vector<std::size_t> items;
            bool blank = true;
            for (std::size_t n = 0; n < lines.size(); ++n) {
                if (n) text.markdown += '\n';
                const auto at = lines[n];
                const auto line = content(at);
                Indent first;
                first.skip(line);
                if (first.offset == line.size()) {
                    text.markdown += line;
                    span = 0;
                    blank = true;
                    continue;
                }
                while (!items.empty() && first.column < items.back()) {
                    items.pop_back();
                    fence = {};
                }
                auto margin = items.empty() ? 0 : items.back();
                Indent marker;
                while (fence.empty() && first.column < margin + 4) {
                    const auto width = listMarker(line.substr(first.offset));
                    if (!width) break;
                    marker = {first.offset + width, first.column + width};
                    first = marker;
                    first.skip(line);
                    // One to four spaces set the content column. Extra indentation
                    // after the first space can start code on the marker line.
                    margin = first.offset == line.size() || first.column > marker.column + 4 ? marker.column + 1 : first.column;
                    items.push_back(margin);
                    blank = true;
                    span = 0;
                }
                if (first.offset == line.size()) {
                    text.markdown += line;
                    continue;
                }
                if (fence.empty() && blank && first.column >= margin + 4) {
                    const std::string padding(margin, ' ');
                    std::string code;
                    auto last = n;
                    for (auto i = n; i < lines.size(); ++i) {
                        const auto part = content(lines[i]);
                        if (part.find_first_not_of(" \t") == part.npos) continue;
                        auto start = i == n ? marker : Indent{};
                        start.skip(part, margin + 4);
                        if (start.column < margin + 4) break;
                        code.append(i - last, '\n');
                        code.append(start.column - 4, ' ');
                        code += part.substr(start.offset);
                        last = i;
                    }
                    std::string delimiter = "```";
                    while (code.contains(delimiter)) delimiter += '`';
                    if (marker.offset) {
                        text.markdown += line.substr(0, marker.offset);
                        text.markdown += ' ';
                    }
                    else text.markdown += padding;
                    text.markdown += delimiter + "aoo\n" + code + "\n" + padding + delimiter;
                    n = last;
                    continue;
                }
                blank = false;
                const auto base = text.markdown.size();
                text.markdown += line;
                const auto body = line.substr(first.offset);
                const auto run = body.substr(0, body.find_first_not_of(body.front()));
                const auto rest = body.substr(run.size());
                const bool bare = rest.find_first_not_of(" \t") == rest.npos;
                if (!fence.empty()) {
                    if (first.column < margin + 4 && run.starts_with(fence) && bare) {
                        fence = {};
                        blank = true;
                    }
                    continue;
                }
                if (first.column < margin + 4 && run.size() >= 3 && (run.front() == '~' || (run.front() == '`' && !rest.contains('`')))) {
                    fence = run;
                    if (bare) text.markdown.insert(base + first.offset + run.size(), "aoo");
                    span = 0;
                    continue;
                }
                for (std::size_t i = 0; i < line.size();) {
                    if (!span && line[i] == '\\') {
                        i += 2;
                        continue;
                    }
                    if (line[i] == '`') {
                        auto end = i + 1;
                        while (end < line.size() && line[end] == '`') ++end;
                        if (!span) span = end - i;
                        else if (span == end - i) span = 0;
                        i = end;
                        continue;
                    }
                    if (!span && line.substr(i).starts_with("[`")) {
                        auto end = line.find('`', i + 2);
                        if (end != line.npos && line.substr(end).starts_with("`]") && !line.substr(end + 2).starts_with('(')) {
                            const auto path = line.substr(i + 2, end - i - 2);
                            if (isPath(path)) {
                                const auto offset = at.end - line.size();
                                const SourceRange range{at.file, offset + i + 2, offset + end};
                                std::optional<Symbol> imported;
                                std::vector<std::pair<SourceRange, SourceRange>> references;
                                std::optional<std::pair<SourceRange, SourceRange>> import;
                                std::vector<std::pair<SourceRange, ImportedName>> qualified;
                                auto target = resolve(declaration, range, path, imported, references, import, qualified);
                                if (target) {
                                    docs.referenceSites.insert(references.begin(), references.end());
                                    if (import) docs.referenceImports.insert(*import);
                                    docs.referenceQualifiedNames.insert(qualified.begin(), qualified.end());
                                }
                                if (target && imported) docs.importedNames[range.file].insert(*imported);
                                if (!target) warn(range, "doc.unknown-path", "No declaration found for " + diagnosticCode(path) + ".");
                                text.links.push_back({base + i, base + end + 2, target});
                                i = end + 2;
                                continue;
                            }
                        }
                    }
                    ++i;
                }
            }
            return text;
        }
    };
} // namespace AOO::Frontend