#pragma once

#include <charconv>
#include <limits>
#include <tuple>

#include "NavigationIndex.hpp"
#include "syntax/CompilerIdentifiers.hpp"

namespace AOO::LSP {
    enum class CursorQueryKind { Completion, Signature, TypesAtCursor, AllTypes };

    inline std::optional<Frontend::StmtID> callableStatement(const Frontend::DeclSyntax& syntax) {
        return std::visit([](const auto& decl) -> std::optional<Frontend::StmtID> {
            using D = std::decay_t<decltype(decl)>;
            if constexpr (std::is_same_v<D, Frontend::FunctionDecl> || std::is_same_v<D, Frontend::OperatorDecl>
                || std::is_same_v<D, Frontend::DestructorDecl>) return decl.body;
            else return {};
        }, syntax);
    }
    struct CursorText {
        Frontend::SourceFile original;
        std::size_t begin, end, offset;
        std::string marker, prefix, previous;
        std::string_view following;
        std::size_t previousEnd = 0;
        bool recoveredAngle = false;
        std::optional<std::size_t> angle;
        std::optional<std::pair<std::size_t, std::string>> afterAngles;
        std::string declarationPlaceholder;
        const bool signatures;
        bool compiler = false, valid = true, path = false, detachedPath = false, cImport = false;
        bool labelColon = false, statementBoundary = false, nextSameLine = false, declarationHead = false;
        bool completingUnwrap = false;
        std::string suffix;

        inline CursorText(const Document& document, std::size_t offset, bool signatures, bool recoverAngles) :
            original(0, SourceInputs::utf8(document.path), *document.text),
            begin(offset), end(offset), offset(offset), marker("__aoo_cursor"), signatures(signatures) {
            using Token = Frontend::TokenKind;
            const auto bytes = original.bytes();
            while (bytes.contains(marker)) marker += '_';
            const auto lexed = Frontend::lex(original);
            const Frontend::Token* prior = nullptr;
            const Frontend::Token* left = nullptr;
            for (const auto& token : lexed.tokens) {
                const auto [file, first, last] = token.range;
                if (first > offset || token.kind == Token::End) break;
                if (offset <= last) {
                    if (signatures && offset == last && (token.kind == Token::Integer || token.kind == Token::Float)) {
                        begin = first;
                        end = last;
                        break;
                    }
                    const bool literal = token.kind == Token::String || token.kind == Token::Character
                        || token.kind == Token::Integer || token.kind == Token::Float || token.kind == Token::FormatText;
                    if (literal && (offset < last || token.kind == Token::Integer || token.kind == Token::Float)) valid = false;
                    if (token.kind == Token::Identifier || token.kind == Token::CompilerIdentifier
                        || (token.kind == Token::Keyword && first < offset)) {
                        begin = first;
                        end = last;
                        compiler = token.kind == Token::CompilerIdentifier;
                        prefix = bytes.substr(begin, offset - begin);
                        break;
                    }
                }
                if (last <= offset) {
                    left = prior;
                    prior = &token;
                }
            }
            const auto between = prior ? prior->range.end : 0;
            const auto gap = bytes.substr(between, begin - std::min(between, begin));
            // Trivia can include complete comments before the cursor.
            for (std::size_t i = 0; i < gap.size();) {
                if (gap.substr(i).starts_with("//")) {
                    const auto line = gap.find_first_of("\r\n", i + 2);
                    if (line == gap.npos) { valid = false; break; }
                    i = line + 1;
                } else if (gap.substr(i).starts_with("/*")) {
                    unsigned depth = 1;
                    i += 2;
                    while (i < gap.size() && depth) {
                        if (gap.substr(i).starts_with("/*")) { ++depth; i += 2; }
                        else if (gap.substr(i).starts_with("*/")) { --depth; i += 2; }
                        else ++i;
                    }
                    if (depth) { valid = false; break; }
                } else ++i;
            }
            const auto spelling = [&](const Frontend::Token& token) {
                return bytes.substr(token.range.begin, token.range.end - token.range.begin);
            };
            for (std::size_t i = 0; i < lexed.tokens.size() && lexed.tokens[i].range.begin < begin; ++i) {
                const auto text = spelling(lexed.tokens[i]);
                if (text == ";") cImport = false;
                if ((text == "import" || text == "export") && i + 2 < lexed.tokens.size()
                    && spelling(lexed.tokens[i + 1]) == "\"C\"" && spelling(lexed.tokens[i + 2]) == ":"
                    && lexed.tokens[i + 1].range.end == lexed.tokens[i + 2].range.begin)
                    cImport = true;
            }
            if (prior) {
                previous = spelling(*prior);
                previousEnd = prior->range.end;
            }
            declarationHead = previous == "if" || previous == "for"
                || (previous == "(" && left && (spelling(*left) == "if" || spelling(*left) == "for"));
            if (previous == ":" && left) {
                const auto root = spelling(*left);
                labelColon = left->kind == Token::Label;
                const bool pathLeft = !labelColon && root != "public" && root != "private" && root != "else";
                path = pathLeft && previousEnd == begin && left->range.end == prior->range.begin;
                detachedPath = pathLeft && !path;
            }
            const auto next = std::ranges::find_if(lexed.tokens, [&](const auto& token) { return token.range.begin >= end; });
            if (next != lexed.tokens.end() && next->kind != Token::End) following = spelling(*next);
            const bool later = following.empty() || original.lineIndex(next->range.begin) > original.lineIndex(begin);
            nextSameLine = !later;
            statementBoundary = previous == "{" || previous == "}" || previous == ";" || labelColon;
            bool nextDereference = false;
            if (!signatures && later && following == "*") {
                std::vector<std::string_view> groups;
                for (const auto& token : lexed.tokens) {
                    if (token.range.begin >= begin) break;
                    const auto text = spelling(token);
                    if (text == "(" || text == "[" || text == "{") groups.push_back(text);
                    if (!groups.empty() && ((text == ")" && groups.back() == "(")
                        || (text == "]" && groups.back() == "[") || (text == "}" && groups.back() == "{"))) groups.pop_back();
                }
                nextDereference = groups.empty() || groups.back() == "{";
            }
            if (!signatures && valid && later && (statementBoundary || nextDereference) && following != ";" && following != "}") {
                Frontend::Interner names;
                const auto syntax = Frontend::lowerAST(original, lexed, Frontend::parse(original, lexed), names);
                const auto surrounds = [&](const auto& at) { return at.begin < begin && begin <= at.end; };
                std::optional<std::size_t> block;
                for (const auto& statement : syntax.stmts)
                    if (std::holds_alternative<Frontend::BlockStmt>(statement.syntax) && surrounds(statement.source))
                        block = std::max(block.value_or(0), statement.source.begin);
                const bool nested = block && std::ranges::any_of(syntax.exprs, [&](const auto& node) {
                    if (const auto* match = std::get_if<Frontend::MatchExpr>(&node.syntax))
                        return *block < match->body.at.source.begin && surrounds(match->body.at.source);
                    return *block < node.source.begin && surrounds(node.source)
                        && std::holds_alternative<Frontend::InitializerExpr>(node.syntax);
                });
                if (block && !nested) suffix = ";";
            }
            if (prior) {
                std::size_t closedAngles = 0;
                std::size_t openAngles = 0;
                std::vector<std::string_view> closedGroups;
                for (auto token = prior; token != lexed.tokens.data(); --token) {
                    const auto text = spelling(*token);
                    if (text == ";" || text == "{" || text == "}") break;
                    if (text == ")" || text == "]") closedGroups.push_back(text);
                    else if (text == "(" || text == "[") {
                        if (closedGroups.empty()) break;
                        closedGroups.pop_back();
                    } else if (closedGroups.empty()) {
                        if (text == ">" || text == ">>") closedAngles += text.size();
                        if (text != "<") continue;
                        const auto* name = token - 1;
                        if (name->kind != Token::Identifier || name->range.end != token->range.begin) continue;
                        if (closedAngles) --closedAngles;
                        else {
                            if (!angle) angle = token->range.begin;
                            ++openAngles;
                        }
                    }
                }
                if (openAngles && recoverAngles) {
                    std::size_t nested = 0, closed = 0;
                    auto after = next;
                    auto followingAngles = next;
                    auto lastCloser = end;
                    for (; after != lexed.tokens.end(); ++after) {
                        const auto text = spelling(*after);
                        if (original.lineIndex(after->range.begin) > original.lineIndex(end) || text == ";" || text == "{"
                            || text == "}" || text == "(" || text == ")" || (text == "]" && after == followingAngles)
                            || after->kind == Token::End) break;
                        if (text == "<") ++nested;
                        if (text != ">" && text != ">>") continue;
                        const auto inner = std::min(nested, text.size());
                        nested -= inner;
                        closed += text.size() - inner;
                        lastCloser = after->range.end;
                        followingAngles = std::next(after);
                        if (closed >= openAngles) { ++after; break; }
                    }
                    const auto missing = openAngles - std::min(openAngles, closed);
                    const auto subsequent = after != lexed.tokens.end() ? spelling(*after) : std::string_view{};
                    std::string repair(missing, '>');
                    if (after != lexed.tokens.end() && original.lineIndex(after->range.begin) > original.lineIndex(end)
                        && (subsequent == "return" || subsequent == "yield" || subsequent == "break" || subsequent == "continue")) repair += ';';
                    if (!repair.empty()) {
                        recoveredAngle = true;
                        suffix.clear();
                        if (lastCloser == end) suffix = std::move(repair);
                        else afterAngles.emplace(lastCloser, std::move(repair));
                    }
                    if (valid && after == followingAngles && (subsequent.empty() || subsequent == "}" || subsequent == "]")
                        && missingDeclarator()) {
                        recoveredAngle = true;
                        declarationPlaceholder = marker + "_declaration";
                        auto name = " " + declarationPlaceholder + "()";
                        if (lastCloser == end) suffix += name;
                        else if (afterAngles) afterAngles->second += name;
                        else afterAngles.emplace(lastCloser, std::move(name));
                    }
                }
            }
            if (previous == "#" && begin == offset) {
                compiler = true;
                begin = prior->range.begin;
                prefix = "#";
            }
        }

        inline std::string replacement() const {
            auto text = std::string(original.bytes());
            if (afterAngles) text.insert(afterAngles->first, afterAngles->second);
            text.replace(begin, end - begin, (completingUnwrap ? "else " : "") + marker + suffix);
            return text;
        }

        inline bool canInsertUnwrap() const {
            using K = Frontend::CSTKind;
            if (previous.empty() || previous == "else" || previous == "." || previous == "->" || following == "else"
                || previous == ";" || previous == "{" || previous == "(" || previous == "[" || previous == "," || labelColon
                || compiler || path || detachedPath || cImport
                || recoveredAngle || afterAngles || !std::string_view("else").starts_with(prefix)
                || !(following.empty() || following == ";" || following == "," || following == ")"
                    || following == "]" || following == "}" || following == "{")) return false;
            auto text = std::string(original.bytes());
            text.replace(begin, end - begin, "else " + marker);
            const Frontend::SourceFile probe(0, {}, std::move(text));
            const auto parsed = Frontend::parse(probe, Frontend::lex(probe));
            const auto invalidPosition = [&](const Frontend::Diagnostic& diagnostic) { return diagnostic.range.begin == begin; };
            if (std::ranges::any_of(parsed.diagnostics, invalidPosition)
                || std::ranges::any_of(parsed.guardedDiagnostics, [&](const auto& entry) { return invalidPosition(entry.diagnostic); })) return false;
            return std::ranges::any_of(parsed.nodes, [&](const auto& node) {
                return node.kind == K::UnwrapExpression && std::ranges::any_of(node.children, [&](auto child) {
                    const auto& leaf = parsed.nodes[child].leaf;
                    return leaf && leaf->range.begin == begin;
                });
            });
        }

        inline bool missingDeclarator() const {
            using K = Frontend::CSTKind;
            const Frontend::SourceFile repaired(0, {}, replacement());
            const auto parsed = Frontend::parse(repaired, Frontend::lex(repaired));
            std::vector<K> parents;
            const auto findAngle = [&](this const auto& self, Frontend::NodeID id) -> bool {
                const auto& node = parsed.nodes[id];
                if (node.leaf) return node.leaf->range.begin == angle;
                if (!std::ranges::any_of(node.children, [&](auto child) { return self(child); })) return false;
                parents.push_back(node.kind);
                return true;
            };
            if (!findAngle(parsed.root) || parents.empty() || parents.front() != K::ComptimeArguments) return false;
            // A type without a name is an error item in a declaration list.
            // The same type in an alias, payload or parameter has a parent of its own.
            const auto error = std::ranges::find(parents, K::Error);
            if (error == parents.end() || error == parents.begin()) return false;
            const auto type = *std::prev(error);
            if (type != K::NamedType && type != K::QualifiedType) return false;
            const auto region = std::find_if(std::next(error), parents.end(), [](K kind) {
                return kind != K::Member && kind != K::TopLevelVisibility && kind != K::Export;
            });
            return region != parents.end() && (*region == K::File || *region == K::MemberBody || *region == K::EnumBody);
        }

        inline bool followedBy(std::string_view token) const {
            return llvm::StringRef(original.bytes().substr(end)).ltrim().starts_with(token);
        }

        inline std::size_t originalOffset(std::size_t adjusted) const {
            if (adjusted <= begin) return adjusted;
            const auto width = marker.size() + suffix.size();
            if (adjusted < begin + width) return begin;
            auto original = end + adjusted - begin - width;
            if (afterAngles && original > afterAngles->first)
                original -= std::min(original - afterAngles->first, afterAngles->second.size());
            return original;
        }
    };

    struct CursorResult {
        json::Value value = nullptr;
        std::vector<std::string> documentation;
        bool retryWithoutAngles = false;
    };

    struct CursorQuery : private NavigationIndex {
        using ID = Frontend::SemanticTypeID;
        using Entry = Declarations::Entry;
        using SourceRange = Frontend::SourceRange;
        using Symbol = Frontend::Symbol;
        using Binding = Frontend::ModuleBinding;
        enum Rank : unsigned { Variant, Local, Named, Own, Imported, Keyword, Builtin, TypeKeyword, TypeNamed, Unimported };
        struct Edit { std::size_t begin, end; std::string text; };
        struct Candidate {
            std::string label;
            std::string insertion, detail;
            const Entry* entry = nullptr;
            std::optional<Edit> import;
            unsigned kind = 1;
            unsigned rank = Keyword;
            bool snippet = false;
            bool call = false;
            bool compatible = false;
            bool separateImport = false;
            std::size_t order = 0;
            std::string module;
        };

        const CursorText& cursor;
        bool snippets, labelDetails;
        std::string_view trigger;
        llvm::function_ref<void()> check;
        BranchMembers branches{declarations, ast};
        std::vector<Candidate> candidates;
        std::optional<Frontend::ASTRef> marker;
        const Frontend::ProgramTypes* definitions = nullptr;
        std::map<std::size_t, ID> definitionBindings;
        ID expected = Frontend::TypeTable::deferred;
        const Frontend::ProgramTypes* expectedTypes = &session.types;
        std::optional<std::pair<Frontend::FileID, Frontend::TypeID>> traitRequirement;
        bool typePosition = false, traitPosition = false, constraintPosition = false, declarationStart = false, incomplete = false;

        inline CursorQuery(const Declarations& declarations, SourceLocations& locations,
            const Boot::AnalysisSession::Syntax& syntax, const CursorText& cursor, bool snippets, bool markdown, bool labelDetails,
            std::string_view trigger, unsigned pointerBits,
            llvm::function_ref<void()> check)
            : NavigationIndex(declarations, locations, syntax, markdown, pointerBits), cursor(cursor), snippets(snippets),
              labelDetails(labelDetails), trigger(trigger), check(check) {}

        inline std::string word(Symbol symbol) const { return std::string(session.names.text(symbol)); }
        inline bool marked(const std::optional<Frontend::SpelledName>& name) const {
            return name && name->at.source.begin == cursor.begin && word(name->symbol) == cursor.marker;
        }

        struct Fact {
            const Frontend::ProgramTypes* types;
            const Frontend::TypedExpression* value;
            inline ID type() const { return value->type; }
        };
        inline Fact fact(Frontend::ExprID id) const {
            if (definitions && details.definitionFacts[id.index]) return {definitions, details.definitionFacts[id.index]};
            if (!details.instances[id.index].empty()) return {&session.types, details.instances[id.index].front().second};
            return {&session.types, &session.types.files.at(ast.file).expressions[id.index]};
        }

        static inline unsigned itemKind(const Entry& entry) {
            switch (entry.kind) {
                case Kind::Namespace: return 9;
                case Kind::Type: case Kind::Struct: return 22;
                case Kind::Enum: return 13;
                case Kind::Interface: return 8;
                case Kind::TypeParameter: return 25;
                case Kind::Constant: return entry.valueParameter || entry.comptime ? 21 : 6;
                case Kind::Property: return 5;
                case Kind::EnumMember: return 20;
                case Kind::Function: return 3;
                case Kind::Method: return 2;
                case Kind::Macro: case Kind::Keyword: return 14;
                default: return 6;
            }
        }

        inline bool matches(std::string_view label) const {
            return label != cursor.declarationPlaceholder && Frontend::startsWithIgnoringCase(label, cursor.prefix);
        }
        static inline bool denotesType(const Entry& entry) {
            return entry.kind == Kind::Type || entry.kind == Kind::Struct || entry.kind == Kind::Enum || entry.kind == Kind::Interface
                || (entry.kind == Kind::TypeParameter && !entry.valueParameter);
        }

        inline bool allowed(const Entry& entry) const {
            if (!typePosition && !traitPosition && !declarationStart) return true;
            if (traitPosition) return entry.kind == Kind::Interface || (entry.typeAlias && entry.typeAlias->trait);
            if (constraintPosition && (entry.kind == Kind::Interface || (entry.typeAlias && entry.typeAlias->trait))) return true;
            if (entry.kind == Kind::TypeParameter) return !entry.valueParameter;
            return entry.kind == Kind::Type || entry.kind == Kind::Struct || entry.kind == Kind::Enum;
        }

        inline void simple(std::string label, unsigned kind, std::string insertion = {}, std::string detail = {}, unsigned rank = Keyword,
            std::size_t order = 0, bool compatible = false) {
            if (!matches(label)) return;
            if (insertion.empty()) insertion = label;
            candidates.push_back({std::move(label), std::move(insertion), std::move(detail), nullptr, {}, kind, rank,
                false, false, compatible, false, order});
        }

        inline ID declaredType(const Entry& entry, const Frontend::ProgramTypes& types) const {
            if (&types == definitions && entry.name.file == ast.file)
                if (const auto found = definitionBindings.find(entry.name.begin); found != definitionBindings.end()) return found->second;
            if (const auto found = types.files.find(entry.name.file); found != types.files.end()) {
                const auto binding = std::ranges::find(found->second.declarations, entry.name, &Frontend::TypedBinding::site);
                if (binding != found->second.declarations.end()) return binding->type;
            }
            return Frontend::TypeTable::deferred;
        }

        inline void add(std::string label, const Entry* entry, unsigned rank, std::optional<Edit> import = {}, std::string module = {},
            bool offerCall = true, bool place = false, std::optional<ID> typed = {}, std::size_t order = 0) {
            if (!entry || !allowed(*entry) || !matches(label)) return;
            const auto wants = expectedTypes->table.valueType(expected);
            const auto wanted = expectedTypes->table[wants].form;
            const bool callableValue = wanted == Frontend::TypeForm::Closure || wanted == Frontend::TypeForm::Function;
            const bool payload = entry->variantPayload.has_value();
            const bool call = offerCall && (entry->runtime || payload) && !typePosition && !traitPosition && !callableValue && !cursor.followedBy("(");
            std::string insertion = label;
            bool hasArguments = false;
            if (call) {
                hasArguments = payload || std::ranges::any_of(entry->runtime->items, [](const auto& param) { return !param.receiver; });
                insertion += snippets && hasArguments ? "($0)" : "()";
            } else if (place && typed && expectedTypes->table[*typed].form == Frontend::TypeForm::Mutable && !cursor.followedBy("!"))
                insertion += '!';
            auto detail = entry->signature;
            if (!module.empty()) detail += " (" + module + ")";
            if ((!typed || *typed <= Frontend::TypeTable::inferred) && expected > Frontend::TypeTable::inferred)
                typed = declaredType(*entry, *expectedTypes);
            if (typed && expectedTypes->table[*typed].form == Frontend::TypeForm::ValueParameter)
                typed = expectedTypes->table[*typed].parts.front();
            if (expected > Frontend::TypeTable::inferred && (!typed || *typed <= Frontend::TypeTable::inferred)
                && entry->type && (entry->kind == Kind::Constant || entry->kind == Kind::Mutable || entry->valueParameter))
                typed = writtenValueType(entry->name.file, *entry->type, *expectedTypes);
            if (typed && (entry->runtime || payload) && !callableValue) {
                const auto& signature = expectedTypes->table[expectedTypes->table.valueType(*typed)];
                if ((signature.form == Frontend::TypeForm::Function || signature.form == Frontend::TypeForm::Closure) && !signature.parts.empty())
                    typed = signature.parts.front();
            }
            const bool variant = entry->kind == Kind::EnumMember && rank == Variant;
            const bool fits = rank != Unimported && (variant || (traitRequirement && satisfiesTrait(*entry))
                || (typed && !denotesType(*entry) && hover.complete(wants, expectedTypes->table) && hover.complete(*typed, expectedTypes->table)
                    && expectedTypes->table[expectedTypes->table.valueType(*typed)].name != "void"
                    && expectedTypes->table.accepts(wants, *typed, true)));
            candidates.push_back({std::move(label), std::move(insertion), std::move(detail), entry, std::move(import),
                itemKind(*entry), rank, call && snippets && hasArguments, call && hasArguments, fits, false, order, std::move(module)});
        }

        inline void add(std::string label, const Binding& binding, unsigned rank, std::optional<Edit> import = {}, std::string module = {},
            bool offerCall = true) {
            if (const auto* id = std::get_if<Frontend::ModuleID>(&binding)) {
                if (matches(label)) candidates.push_back({label, label, module, nullptr, std::move(import), 9, rank,
                    false, false, false, false, 0, std::move(module)});
            } else if (std::holds_alternative<Frontend::CKeywordType>(binding)) simple(std::move(label), 22);
            else add(std::move(label), declarations.find(binding), rank, std::move(import), std::move(module), offerCall);
        }

        inline const Frontend::NameUse* use(Frontend::TypeOrExpr id) const { return declarations.primary(ast.file, id); }

        inline const Entry* target(Frontend::ExprID expr) const {
            const auto checked = fact(expr);
            if (checked.value->traitDeclaration) return declarations.find(*checked.value->traitDeclaration);
            if (checked.value->target) {
                const auto ref = *checked.value->target;
                const auto& callee = ast.exprs[expr.index].syntax;
                const auto* name = std::get_if<Frontend::NameExpr>(&callee);
                const auto* path = std::get_if<Frontend::PathExpr>(&callee);
                const auto* variant = declarations.find(ref, true);
                const auto named = name ? name->name : path ? path->segment.name : std::nullopt;
                if (variant && named && declarations.text(variant->name) == word(named->symbol)) return variant;
                if (const auto* found = declarations.find(ref)) return found;
            }
            if (const auto* known = use(expr)) return declarations.find(known->target);
            return nullptr;
        }

        inline const Frontend::NameIndex::TypeMembers* members(const Frontend::TypeTable& table, ID id) const {
            const auto& shape = table[table.valueType(id)];
            const auto* site = shape.declaration ? &*shape.declaration : nullptr;
            if (!site) return nullptr;
            const auto& tables = shape.form == Frontend::TypeForm::Trait ? declarations.traits : session.index->members;
            const auto found = tables.find(*site);
            return found == tables.end() ? nullptr : &found->second;
        }

        inline void memberItems(const Frontend::NameIndex::TypeMembers& table, bool path, bool fields = false,
            const std::set<Symbol, Frontend::SymbolOrder>& given = {}, const std::vector<Frontend::DeclarationRef>* enabled = nullptr) {
            for (const auto& [symbol, binding] : table.names) {
                if (check) check();
                if (given.contains(symbol) || !table.fieldVisible(symbol, {ast.file, cursor.begin, cursor.begin}, session.names)) continue;
                if (fields && binding.kind != "field") continue;
                if (path && binding.kind != "method" && binding.kind != "variant") continue;
                if (!path && !fields && binding.kind != "field" && binding.kind != "field-pack" && binding.kind != "method") continue;
                if (enabled && binding.kind == "method") {
                    const auto* ref = binding.identity ? std::get_if<Frontend::DeclarationRef>(&*binding.identity) : nullptr;
                    const auto* fn = ref ? std::get_if<Frontend::FunctionDecl>(&astFor(ref->file).decls[ref->declaration.index].syntax) : nullptr;
                    if (fn && fn->condition && std::ranges::find(*enabled, *ref) == enabled->end()) continue;
                }
                if (const auto* entry = declarations.find(binding)) {
                    if (entry->runtime && !path && (entry->runtime->items.empty() || !entry->runtime->items.front().receiver)) continue;
                    const auto* ref = binding.identity ? std::get_if<Frontend::DeclarationRef>(&*binding.identity) : nullptr;
                    const auto ordinal = [&](const auto& entries) -> std::size_t {
                        return ref ? std::ranges::find(entries, *ref) - entries.begin() : entries.size();
                    };
                    if (fields) {
                        const auto name = word(symbol);
                        if (matches(name)) candidates.push_back({name, name + (cursor.followedBy("=") ? "" : " = "),
                            entry->signature, entry, {}, 5, Local, false, false, false, false, ordinal(table.fields)});
                    } else if (binding.kind == "variant") add(word(symbol), entry, Variant, {}, {}, true, false, {}, ordinal(table.variants));
                    else if (binding.kind == "field" || binding.kind == "field-pack")
                        add(word(symbol), entry, Local, {}, {}, true, false, {}, ordinal(table.fields));
                    else add(word(symbol), entry, Own);
                }
            }
        }

        inline void memberItems(const Frontend::MemberExpr& member) {
            const auto receiver = fact(member.operand);
            const auto& table = receiver.types->table;
            auto id = table.valueType(receiver.type());
            if (member.dereference) {
                if (table[id].form != Frontend::TypeForm::Pointer) return;
                id = table.valueType(table[id].parts.front());
            }
            const auto form = table[id].form;
            if (form == Frontend::TypeForm::Slice) {
                simple("len", 2, cursor.followedBy("(") ? "len" : "len()", "usize len(self)", Own);
                simple("ptr", 2, cursor.followedBy("(") ? "ptr" : "ptr()", table.spelling(table[id].parts.front()) + "* ptr(self)", Own);
            }
            if (form == Frontend::TypeForm::Range || form == Frontend::TypeForm::InclusiveRange) {
                const auto element = table.spelling(table[id].parts.front());
                simple("start", 5, {}, element + " start", Local, 0);
                simple("end", 5, {}, element + " end", Local, 1);
            }
            if (table[id].name == "f32" || table[id].name == "f64") {
                const auto bits = table[id].name == "f32" ? "u32" : "u64";
                simple("toBits", 2, cursor.followedBy("(") ? "toBits" : "toBits()", std::string(bits) + " toBits(self)", Own);
            }
            if (const auto* known = members(table, id); known && form != Frontend::TypeForm::Trait) {
                memberItems(*known, false, false, {}, &receiver.types->cursorNominalMethods);
                traitItems(*receiver.types);
                return;
            }
            if (form == Frontend::TypeForm::TraitSelf && !table[id].parts.empty())
                if (const auto* known = members(table, table[id].parts.front())) memberItems(*known, false);
            std::set<Symbol, Frontend::SymbolOrder> names;
            for (const auto* tables : {&declarations.traits, &session.index->members})
                for (const auto& [owner, entries] : *tables) for (const auto& [symbol, entry] : entries.names)
                    if (matches(session.names.text(symbol))) names.insert(symbol);
            for (const auto name : names) {
                if (check) check();
                if (const auto* entry = branches.completion(member.operand, member.dereference, name,
                    {ast.file, cursor.begin, cursor.begin}, {details.initializers, details.conditionalBindings}))
                    add(word(name), entry, entry->kind == Kind::Property ? Local : Own, {}, {}, true, false, {},
                        entry->kind == Kind::Property ? entry->name.begin : 0);
            }
            traitItems(*receiver.types);
        }

        inline bool visibleTrait(Frontend::DeclarationRef trait) const {
            const auto visible = [&](const auto& entry) {
                const auto* ref = std::get_if<Frontend::DeclarationRef>(&entry.second);
                if (!ref) return false;
                if (*ref == trait) return true;
                const auto* alias = std::get_if<Frontend::AliasDecl>(&astFor(ref->file).decls[ref->declaration.index].syntax);
                const auto* use = alias && alias->trait ? declarations.primary(ref->file, alias->target) : nullptr;
                return use && use->target.identity && *use->target.identity == Binding{trait};
            };
            return std::ranges::any_of(scope().names, visible) || std::ranges::any_of(scope().imports, visible);
        }

        inline std::optional<std::pair<std::string, std::string>> exportedName(Frontend::DeclarationRef ref) const {
            std::optional<std::pair<std::string, std::string>> best;
            const auto wanted = session.graph.blockOwner(ref);
            for (std::size_t i = 1; i < session.graph.modules.size(); ++i) {
                const auto path = modulePath({i});
                for (const auto& [symbol, bindings] : session.graph.modules[i].exports) {
                    const auto selected = session.graph.modules[i].lookupPathStep(symbol, false, true);
                    const auto* binding = std::get_if<Binding>(&selected);
                    const auto* from = binding ? std::get_if<Frontend::DeclarationRef>(binding) : nullptr;
                    if (!from || session.graph.blockOwner(*from) != wanted) continue;
                    const auto name = word(symbol);
                    if (scope().names.contains(symbol) || scope().imports.contains(symbol) || names.cursorBindings.contains(symbol)) continue;
                    if (!best || std::tuple{path.size() + name.size(), path, name}
                        < std::tuple{best->first.size() + best->second.size(), best->first, best->second}) best = {path, name};
                }
            }
            return best;
        }

        inline void traitItems(const Frontend::ProgramTypes& types) {
            std::map<std::string, std::vector<std::pair<Frontend::DeclarationRef, Frontend::DeclarationRef>>, std::less<>> methods;
            for (const auto& [trait, method] : types.cursorMethods)
                if (const auto* entry = declarations.find(method)) {
                    auto name = declarations.text(entry->name);
                    if (matches(name)) methods[std::move(name)].emplace_back(trait, method);
                }
            for (const auto& [name, options] : methods) {
                const auto visible = std::ranges::count_if(options, [&](const auto& option) { return visibleTrait(option.first); });
                if (visible == 1) {
                    const auto option = std::ranges::find_if(options, [&](const auto& option) { return visibleTrait(option.first); });
                    add(name, declarations.find(option->second), Own);
                } else if (visible == 0 && !std::ranges::any_of(candidates, [&](const auto& item) { return item.label == name; })) {
                    if (cursor.prefix.empty()) { incomplete = true; continue; }
                    for (const auto& [trait, method] : options)
                        if (const auto path = exportedName(trait)) {
                            const auto* declaration = declarations.find(trait);
                            const auto traitName = declaration ? declarations.text(declaration->name) : path->second;
                            const auto count = candidates.size();
                            add(name, declarations.find(method), Unimported, addImport(path->first, path->second),
                                traitName + " from " + path->first.substr(0, path->first.size() - 1));
                            if (candidates.size() != count) {
                                candidates.back().separateImport = true;
                                candidates.back().module = path->first.substr(0, path->first.size() - 1);
                            }
                        }
                }
            }
        }

        inline const Frontend::FileScope& scope() const { return session.graph.files.at(ast.file); }

        inline void moduleItems(Frontend::ModuleID id, bool importing, bool modulesOnly = false) {
            const auto& module = session.graph.modules[id.index];
            for (const auto& [symbol, child] : module.children) {
                if (const auto entry = module.lookupPathStep(symbol, id == scope().module); std::holds_alternative<Binding>(entry))
                    add(word(symbol), Binding{child}, 1, {}, {}, !importing);
            }
            if (modulesOnly) return;
            for (const auto& [symbol, binding] : module.names) {
                if (const auto entry = module.lookupPathStep(symbol, id == scope().module, importing); std::holds_alternative<Binding>(entry))
                    add(word(symbol), std::get<Binding>(entry), 1, {}, {}, !importing);
            }
        }

        inline void cItems() {
            const auto& table = session.imports.standardScope.contains(ast.file) ? session.imports.standard : session.imports.common;
            for (const auto& [name, item] : table.items) add(word(name), Binding{item}, 1, {}, {}, false);
            for (const auto& [name, item] : table.keywords) add(word(name), Binding{item}, 1, {}, {}, false);
        }

        inline void pathItems(Frontend::TypeOrExpr base) {
            if (const auto* reference = use(base); reference && reference->target.identity)
                if (const auto* module = std::get_if<Frontend::ModuleID>(&*reference->target.identity)) {
                    moduleItems(*module, false);
                    return;
                }
            const auto& typedPath = definitions && (definitions->cursorPack || definitions->cursorHandle) ? *definitions : session.types;
            if (typedPath.cursorPack) {
                simple("len", 10, {}, "usize, the number of elements.");
                return;
            }
            if (typedPath.cursorHandle) {
                const auto kind = *typedPath.cursorHandle == Frontend::HandleKind::Capture ? Frontend::HandleKind::Parameter : *typedPath.cursorHandle;
                for (const auto& item : Frontend::handleItems)
                    if (item.handle == kind) simple(std::string(item.name), 10, {}, std::string(item.produces) + ", " + std::string(item.meaning));
                return;
            }
            auto entire = std::string_view(session.sources.file(ast.file).bytes()).substr(0, cursor.begin);
            auto path = llvm::StringRef(entire).rtrim();
            path.consume_back(":");
            const auto last = path.rsplit(':').second;
            if (last == "type" || last == "enum" || last == "trait") {
                for (const auto& item : Frontend::reflectionItems)
                    if ((item.space == Frontend::ReflectionSpace::Type && last == "type")
                        || (item.space == Frontend::ReflectionSpace::Enum && last == "enum")
                        || (item.space == Frontend::ReflectionSpace::Trait && last == "trait"))
                        simple(std::string(item.name), 10, {}, std::string(item.produces));
                return;
            }
            if (const auto* id = std::get_if<Frontend::ExprID>(&base)) {
                const auto value = fact(*id);
                if (const auto* table = members(value.types->table, value.type()))
                    memberItems(*table, true, false, {}, &value.types->cursorNominalMethods);
            }
            const auto* reference = use(base);
            const auto* ref = reference && reference->target.identity
                ? std::get_if<Frontend::DeclarationRef>(&*reference->target.identity) : nullptr;
            if (ref) {
                const auto owner = session.graph.blockOwner(*ref);
                const auto key = Site{owner.file, owner.declaration.index};
                if (const auto found = session.index->members.find(key); found != session.index->members.end()) {
                    const auto& enabled = definitions ? definitions->cursorNominalMethods : session.types.cursorNominalMethods;
                    memberItems(found->second, true, false, {}, &enabled);
                }
                if (const auto found = declarations.traits.find(key); found != declarations.traits.end()) memberItems(found->second, true);
            }
            simple("type", 9);
            if (ref && std::holds_alternative<Frontend::EnumDecl>(session.index->files.at(ref->file)->ast.decls[ref->declaration.index].syntax))
                simple("enum", 9);
            if (ref && std::holds_alternative<Frontend::TraitDecl>(session.index->files.at(ref->file)->ast.decls[ref->declaration.index].syntax))
                simple("trait", 9);
        }

        inline bool imports() {
            for (const auto& node : ast.decls) {
                const auto* import = std::get_if<Frontend::ImportDecl>(&node.syntax);
                if (!import || !(node.source.begin <= cursor.begin && cursor.begin < node.source.end)) continue;
                if (cursor.previous == "as" || marked(import->alias)) return true;
                Frontend::ModuleID id{0};
                const auto descend = [&](const std::vector<Frontend::SpelledName>& path) {
                    for (const auto& segment : path) {
                        if (segment.at.source.begin >= cursor.begin) break;
                        if (import->ownExport || import->cImport) return false;
                        const auto& children = session.graph.modules[id.index].children;
                        const auto child = children.find(segment.symbol);
                        if (child == children.end()) return false;
                        id = child->second;
                    }
                    return true;
                };
                const auto containsCursor = [&](const SourceRange& range) {
                    return range.begin <= cursor.begin && cursor.begin < range.end;
                };
                const auto branch = [&](this const auto& branch, const Frontend::ImportBranch& part) -> bool {
                    const auto children = [&](const std::vector<Frontend::ImportBranch>& branches) {
                        return std::ranges::all_of(branches, [&](const auto& child) { return branch(child); });
                    };
                    if (const auto* name = std::get_if<Frontend::ImportName>(&part.syntax); name && containsCursor(name->at.source))
                        return !marked(name->alias) && descend(name->path) && children(name->children);
                    if (const auto* group = std::get_if<Frontend::ImportGroup>(&part.syntax); group && containsCursor(group->at.source))
                        return children(group->branches);
                    return true;
                };
                if (!descend(import->root) || (import->tail && !branch(*import->tail))) return true;
                if (import->cImport) cItems();
                else if (import->ownExport) {
                    const auto& module = session.graph.modules[scope().module.index];
                    const bool alias = cursor.followedBy("as");
                    for (const auto& [symbol, binding] : module.names) {
                        const auto entry = module.lookupPathStep(symbol, true, true);
                        if ((alias || !module.exports.contains(symbol)) && std::holds_alternative<Binding>(entry))
                            add(word(symbol), std::get<Binding>(entry), 1, {}, {}, false);
                    }
                } else {
                    const bool modulesOnly = import->module || id.index == 0 || (import->reexport && id == scope().module);
                    moduleItems(id, true, modulesOnly);
                }
                return true;
            }
            return false;
        }

        struct CallSite {
            const Entry* entry = nullptr;
            const Frontend::Arguments* runtime = nullptr;
            const Frontend::ComptimeArgumentList* comptime = nullptr;
            std::optional<Frontend::ExprID> callee;
            SourceRange arguments{};
        };

        inline CallSite callSite() const {
            CallSite best;
            const auto relevant = [&](const auto& args) {
                const auto at = args.at.source;
                return at.begin < cursor.begin && cursor.begin < at.end && (!best.arguments.end || at.begin >= best.arguments.begin);
            };
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i].syntax;
                if (const auto* call = std::get_if<Frontend::CallExpr>(&node); call && relevant(call->arguments)) {
                    const auto* entry = target(call->callee);
                    const auto value = fact(Frontend::ExprID{i});
                    if (value.value->target)
                        if (const auto* variant = declarations.find(*value.value->target, true)) {
                            const auto* callee = use(call->callee);
                            if (callee && callee->name && declarations.text(variant->name) == word(*callee->name)) entry = variant;
                        }
                    const auto callee = fact(call->callee);
                    if ((!entry || entry->kind == Kind::Enum) && callee.value->expected > Frontend::TypeTable::inferred) {
                        if (const auto* table = members(callee.types->table, callee.value->expected); table && table->enumeration) {
                            if (const auto* use = this->use(call->callee); use && use->name)
                                if (const auto found = table->names.find(*use->name); found != table->names.end() && found->second.kind == "variant")
                                    entry = declarations.find(found->second);
                        }
                    }
                    best = {entry, &call->arguments, nullptr, call->callee, call->arguments.at.source};
                }
                const auto checkArgs = [&](const auto& args) {
                    if (!args || !relevant(*args) || args->at.source.begin != cursor.angle) return;
                    const auto* entry = target(Frontend::ExprID{i});
                    if (entry && entry->comptime) best = {entry, nullptr, &*args, Frontend::ExprID{i}, args->at.source};
                };
                if (const auto* name = std::get_if<Frontend::NameExpr>(&node)) checkArgs(name->arguments);
                if (const auto* path = std::get_if<Frontend::PathExpr>(&node)) checkArgs(path->segment.arguments);
                if (const auto* member = std::get_if<Frontend::MemberExpr>(&node)) checkArgs(member->member.arguments);
            }
            for (std::size_t i = 0; i < ast.types.size(); ++i) {
                const auto checkArgs = [&](const auto& args) {
                    if (!args || !relevant(*args) || args->at.source.begin != cursor.angle) return;
                    const auto* name = use(Frontend::TypeID{i});
                    const auto* entry = name ? declarations.find(name->target) : nullptr;
                    if (entry && entry->comptime) best = {entry, nullptr, &*args, {}, args->at.source};
                };
                if (const auto* name = std::get_if<Frontend::NamedType>(&ast.types[i].syntax)) checkArgs(name->arguments);
                if (const auto* path = std::get_if<Frontend::PathType>(&ast.types[i].syntax)) checkArgs(path->segment.arguments);
            }
            return best;
        }

        struct ParameterHelp {
            std::optional<Symbol> name;
            std::string label;
            bool pack = false, takes = false, grants = false;
        };

        inline std::vector<ParameterHelp> parameters(const CallSite& call) const {
            std::vector<ParameterHelp> params;
            if (call.comptime) {
                if (call.entry && call.entry->comptime) for (const auto& param : call.entry->comptime->items)
                    params.push_back({param.name ? std::optional{param.name->symbol} : std::nullopt,
                        declarations.text(param.at.source), param.pack});
                return params;
            }
            if (call.entry && call.entry->variantPayload) {
                params.push_back({{}, declarations.text(astFor(call.entry->name.file).types[call.entry->variantPayload->index].source)});
            } else if (call.entry && call.entry->runtime) {
                const bool bound = call.callee && std::holds_alternative<Frontend::MemberExpr>(ast.exprs[call.callee->index].syntax);
                for (const auto& param : call.entry->runtime->items) {
                    if (bound && param.receiver) continue;
                    const bool grant = param.type && llvm::StringRef(declarations.text(astFor(param.at.source.file).types[param.type->index].source)).ends_with("!");
                    params.push_back({param.name ? std::optional{param.name->symbol} : std::nullopt,
                        declarations.text(param.at.source), param.pack, param.transfer, grant || param.mutableReceiver});
                }
            } else if (call.callee) {
                const auto value = fact(*call.callee);
                const auto& table = value.types->table;
                const auto& signature = table[table.valueType(value.type())];
                if (signature.form == Frontend::TypeForm::Closure || signature.form == Frontend::TypeForm::Function)
                    for (std::size_t i = 1; i < signature.parts.size(); ++i) {
                        const bool transfer = i <= signature.transfers.size() && signature.transfers[i - 1];
                        params.push_back({{}, (transfer ? "~" : "") + table.spelling(signature.parts[i]), false, transfer,
                            table[signature.parts[i]].form == Frontend::TypeForm::Mutable});
                    }
            }
            return params;
        }

        inline const Frontend::AST& astFor(Frontend::FileID file) const { return session.index->files.at(file)->ast; }

        inline ID writtenValueType(Frontend::FileID file, Frontend::TypeID id, const Frontend::ProgramTypes& types) const {
            const auto& node = astFor(file).types[id.index];
            if (const auto* group = std::get_if<Frontend::GroupType>(&node.syntax)) return writtenValueType(file, group->type, types);
            const auto* use = declarations.primary(file, id);
            if (const auto* entry = use ? declarations.find(use->target) : nullptr) return declaredType(*entry, types);
            if (const auto built = types.table.find({Frontend::TypeForm::Primitive, declarations.text(node.source)})) return *built;
            return Frontend::TypeTable::deferred;
        }

        using TypeIdentity = std::variant<Site, std::string>;
        std::optional<std::map<TypeIdentity, std::set<Site>>> traitImplementations;

        inline std::optional<TypeIdentity> typeIdentity(Frontend::FileID file, Frontend::TypeID id, std::set<Site>& seen) const {
            const auto& node = astFor(file).types[id.index];
            if (!seen.emplace(file, node.source.begin).second) return {};
            if (const auto* group = std::get_if<Frontend::GroupType>(&node.syntax)) return typeIdentity(file, group->type, seen);
            if (const auto* named = std::get_if<Frontend::NamedType>(&node.syntax); named && named->arguments) return {};
            if (const auto* path = std::get_if<Frontend::PathType>(&node.syntax); path && path->segment.arguments) return {};
            const auto* name = declarations.primary(file, id);
            if (const auto* entry = name ? declarations.find(name->target) : nullptr) {
                if (entry->comptime) return {};
                if (entry->typeAlias) return typeIdentity(entry->name.file, entry->typeAlias->target, seen);
                if (entry->kind == Kind::Struct || entry->kind == Kind::Enum || entry->kind == Kind::Interface)
                    return Site{entry->name.file, entry->name.begin};
            }
            const auto spelling = declarations.text(node.source);
            if (session.types.table.find({Frontend::TypeForm::Primitive, spelling})) return spelling;
            return {};
        }

        inline void indexTraitImplementations() {
            if (traitImplementations) return;
            traitImplementations.emplace();
            const auto insert = [&](Frontend::DeclarationRef ref, std::optional<TypeIdentity> owner) {
                if (!owner) return;
                const auto& impl = std::get<Frontend::TraitImplementationDecl>(astFor(ref.file).decls[ref.declaration.index].syntax);
                if (impl.condition || impl.forwarding || impl.trait.empty() || !impl.trait.back().name || impl.trait.back().arguments) return;
                const auto at = impl.trait.back().name->at.source;
                const auto& uses = session.resolved.at(ref.file).uses;
                const auto name = std::ranges::find(uses, at, &Frontend::NameUse::range);
                const auto* entry = name == uses.end() ? nullptr : declarations.find(name->target);
                if (!entry || entry->comptime) return;
                std::set<Site> seen;
                const auto trait = entry->typeAlias ? typeIdentity(entry->name.file, entry->typeAlias->target, seen)
                    : std::optional<TypeIdentity>{Site{entry->name.file, entry->name.begin}};
                if (const auto* site = trait ? std::get_if<Site>(&*trait) : nullptr) (*traitImplementations)[*owner].insert(*site);
            };
            for (const auto& module : session.graph.modules) for (auto ref : module.implementations) {
                const auto& impl = std::get<Frontend::TraitImplementationDecl>(astFor(ref.file).decls[ref.declaration.index].syntax);
                std::set<Site> seen;
                if (impl.target) insert(ref, typeIdentity(ref.file, *impl.target, seen));
            }
            for (const auto& [site, members] : session.index->members) {
                if (members.implementations.empty()) continue;
                const auto* entry = declarations.find(Frontend::DeclarationRef{site.first, Frontend::DeclID{site.second}});
                if (!entry || entry->comptime) continue;
                for (auto ref : members.implementations) insert(ref, Site{entry->name.file, entry->name.begin});
            }
        }

        inline bool satisfiesTrait(const TypeIdentity& candidate) {
            indexTraitImplementations();
            const auto implementations = traitImplementations->find(candidate);
            if (implementations == traitImplementations->end()) return false;
            const auto [file, written] = *traitRequirement;
            const auto matches = [&](this const auto& self, Frontend::TypeID id) -> bool {
                const auto& syntax = astFor(file).types[id.index].syntax;
                if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) return self(group->type);
                if (const auto* combined = std::get_if<Frontend::TraitCombinationType>(&syntax))
                    return word(combined->operation) == "&" ? self(combined->left) && self(combined->right)
                        : self(combined->left) || self(combined->right);
                std::set<Site> seen;
                const auto trait = typeIdentity(file, id, seen);
                const auto* site = trait ? std::get_if<Site>(&*trait) : nullptr;
                return site && implementations->second.contains(*site);
            };
            return matches(written);
        }

        inline bool satisfiesTrait(const Entry& entry) {
            if (entry.comptime) return false;
            if (entry.typeAlias) {
                std::set<Site> seen;
                const auto type = typeIdentity(entry.name.file, entry.typeAlias->target, seen);
                return type && satisfiesTrait(*type);
            }
            if (entry.kind == Kind::TypeParameter && entry.type) {
                const auto [file, wanted] = *traitRequirement;
                std::set<Site> candidateSeen, wantedSeen;
                const auto candidate = typeIdentity(entry.name.file, *entry.type, candidateSeen);
                const auto required = typeIdentity(file, wanted, wantedSeen);
                return candidate && required && candidate == required;
            }
            return satisfiesTrait(TypeIdentity{Site{entry.name.file, entry.name.begin}});
        }

        inline void runtimeExpected(const CallSite& call, std::size_t active) {
            if (!call.runtime || !call.callee || hover.complete(expected, expectedTypes->table)) return;
            const auto callee = fact(*call.callee);
            const auto& table = callee.types->table;
            auto signature = callee.type();
            if (signature <= Frontend::TypeTable::inferred && call.entry) signature = declaredType(*call.entry, *callee.types);
            const auto& callable = table[table.valueType(signature)];
            const bool bound = call.entry && call.entry->runtime && !call.entry->runtime->items.empty()
                && call.entry->runtime->items.front().receiver && std::holds_alternative<Frontend::MemberExpr>(ast.exprs[call.callee->index].syntax);
            const auto slot = active + 1 + static_cast<unsigned>(bound);
            if ((callable.form == Frontend::TypeForm::Function || callable.form == Frontend::TypeForm::Closure) && slot < callable.parts.size()) {
                expected = callable.parts[slot];
                expectedTypes = callee.types;
            } else if (call.entry && call.entry->runtime && slot <= call.entry->runtime->items.size()) {
                const auto& param = call.entry->runtime->items[slot - 1];
                if (param.type) {
                    expected = writtenValueType(param.at.source.file, *param.type, *callee.types);
                    expectedTypes = callee.types;
                }
            }
        }

        struct ArgumentProgress {
            std::set<std::size_t> supplied;
            std::size_t active = 0;
        };

        inline ArgumentProgress progress(const CallSite& call, const std::vector<ParameterHelp>& parameters) const {
            ArgumentProgress result;
            if (parameters.empty()) return result;
            std::size_t prior = 0;
            std::optional<Symbol> named;
            const auto visit = [&](const auto& arg) {
                if (arg.name && arg.name->at.source.begin <= cursor.begin && cursor.begin < arg.at.source.end) named = arg.name->symbol;
                if (arg.at.source.end > cursor.begin || marked(arg.name)) return;
                if (arg.name) {
                    const auto index = std::ranges::find(parameters, std::optional{arg.name->symbol}, &ParameterHelp::name);
                    if (index != parameters.end()) result.supplied.insert(index - parameters.begin());
                } else ++prior;
            };
            if (call.runtime) for (const auto& arg : call.runtime->items) visit(arg);
            else if (call.comptime) for (const auto& item : call.comptime->items)
                if (const auto* arg = std::get_if<Frontend::ComptimeArgument>(&item)) visit(*arg);
            for (std::size_t i = 0; i < parameters.size(); ++i) {
                if (named && parameters[i].name == named) { result.active = i; return result; }
            }
            for (std::size_t i = 0; i < parameters.size(); ++i) {
                if (result.supplied.contains(i)) continue;
                if (parameters[i].pack || prior == 0) { result.active = i; return result; }
                result.supplied.insert(i);
                --prior;
            }
            result.active = parameters.size() - 1;
            return result;
        }

        inline json::Value signature(const CallSite& call, const std::vector<ParameterHelp>& args, ArgumentProgress state) {
            if (!call.arguments.end || (args.empty() && !call.entry)) return nullptr;
            if (call.comptime && (!call.entry || !call.entry->comptime)) return nullptr;
            std::string label = call.entry && (call.comptime || call.entry->runtime || call.entry->kind == Kind::EnumMember)
                ? call.entry->signature : std::string{};
            if (label.empty() && call.callee) {
                const auto value = fact(*call.callee);
                label = value.types->table.spelling(value.type());
            }
            if (label.empty()) return nullptr;
            json::Array params;
            for (const auto& param : args) params.push_back(json::Object{{"label", param.label}});
            json::Object entry{{"label", label}, {"parameters", std::move(params)}};
            if (call.entry) {
                auto docs = hover.documentation(call.entry->documentation.value_or(call.entry->name));
                if (!docs.empty()) entry["documentation"] = json::Object{{"kind", result.markdown ? "markdown" : "plaintext"}, {"value", std::move(docs)}};
            }
            json::Object response{{"signatures", json::Array{std::move(entry)}}, {"activeSignature", 0}};
            if (!args.empty()) response["activeParameter"] = state.active;
            return response;
        }

        inline const Frontend::NameIndex::TypeMembers* initializerDeclaredMembers(Frontend::ExprID id) const {
            std::optional<Frontend::TypeOrExpr> type;
            for (const auto& node : ast.decls) {
                const auto* vars = std::get_if<Frontend::VariableDecl>(&node.syntax);
                if (!vars) continue;
                for (const auto& var : vars->declarators) {
                    const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&ast.exprs[var.initializer.index].syntax);
                    if (unwrap && unwrap->operand == id) type = vars->type;
                }
            }
            auto file = ast.file;
            std::set<Site> aliases;
            while (type) {
                if (const auto* id = std::get_if<Frontend::TypeID>(&*type)) {
                    const auto& syntax = astFor(file).types[id->index].syntax;
                    if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) { type = group->type; continue; }
                    if (const auto* qual = std::get_if<Frontend::QualifierType>(&syntax); qual && word(qual->qualifier) == "!") {
                        type = qual->type;
                        continue;
                    }
                }
                const auto* name = declarations.primary(file, *type);
                const auto* ref = name && name->target.identity ? std::get_if<Frontend::DeclarationRef>(&*name->target.identity) : nullptr;
                if (!ref) return nullptr;
                const auto owner = session.graph.blockOwner(*ref);
                const Site site{owner.file, owner.declaration.index};
                if (const auto found = session.index->members.find(site); found != session.index->members.end()) return &found->second;
                const auto* alias = std::get_if<Frontend::AliasDecl>(&astFor(ref->file).decls[ref->declaration.index].syntax);
                if (!alias || !aliases.insert(site).second) return nullptr;
                file = ref->file;
                type = alias->target;
            }
            return nullptr;
        }

        inline bool initializerItems() {
            if (cursor.previous != "{" && cursor.previous != ",") return false;
            const Frontend::InitializerExpr* selected = nullptr;
            std::optional<Frontend::ExprID> id;
            SourceRange range{};
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                const auto* init = std::get_if<Frontend::InitializerExpr>(&node.syntax);
                if (init && node.source.begin < cursor.begin && cursor.begin < node.source.end && node.source.begin >= range.begin) {
                    selected = init;
                    range = node.source;
                    id = Frontend::ExprID{i};
                }
            }
            if (!selected) return false;
            const auto value = fact(*id);
            const auto& table = value.types->table;
            const auto* shape = members(table, value.type());
            if (!shape) shape = members(table, value.value->expected);
            if (!shape) shape = members(expectedTypes->table, expected);
            if (!shape) shape = initializerDeclaredMembers(*id);
            if (!shape || shape->positional || shape->enumeration) return false;
            std::set<Symbol, Frontend::SymbolOrder> given;
            for (const auto& item : selected->items) if (item.field && !marked(item.field)) given.insert(item.field->symbol);
            memberItems(*shape, false, true, given);
            return true;
        }

        inline bool containsCursor(SourceRange range) const {
            return range.begin <= cursor.begin && cursor.begin < range.end;
        }

        inline SourceRange bodyRange(Frontend::BodySyntax body) const {
            return std::visit([&](const auto& id) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(id)>, Frontend::StmtID>) return ast.stmts[id.index].source;
                else return ast.exprs[id.index].source;
            }, body);
        }

        inline bool matchItems() {
            const Frontend::MatchBody* selected = nullptr;
            Frontend::ExprID subject{};
            const std::vector<Frontend::DeclarationRef>* failures = nullptr;
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                const auto choose = [&](Frontend::ExprID value, const Frontend::MatchBody& body, bool failureOnly) {
                    if (containsCursor(body.at.source) && (!selected || body.at.source.begin >= selected->at.source.begin)) {
                        selected = &body;
                        subject = value;
                        failures = failureOnly ? &fact(Frontend::ExprID{i}).value->failures : nullptr;
                    }
                };
                if (const auto* match = std::get_if<Frontend::MatchExpr>(&node.syntax)) choose(match->scrutinee, match->body, false);
                if (const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&node.syntax); unwrap && unwrap->handler.match)
                    choose(unwrap->operand, *unwrap->handler.match, true);
            }
            if (!selected || std::ranges::any_of(selected->arms, [&](const auto& arm) { return containsCursor(bodyRange(arm.body)); }))
                return false;
            const auto value = fact(subject);
            const auto* table = members(value.types->table, value.type());
            if (!table || !table->enumeration) {
                namesInScope(false, false, {});
                simple("true", 14);
                simple("false", 14);
                return true;
            }
            std::set<Symbol, Frontend::SymbolOrder> handled;
            bool otherwise = false;
            for (const auto& arm : selected->arms) {
                otherwise |= arm.otherwise;
                for (auto pattern : arm.patterns) {
                    const auto* operand = std::get_if<Frontend::OperandPattern>(&ast.patterns[pattern.index].syntax);
                    if (!operand) continue;
                    auto expr = operand->expression;
                    if (const auto* call = std::get_if<Frontend::CallExpr>(&ast.exprs[expr.index].syntax)) expr = call->callee;
                    const auto& name = ast.exprs[expr.index].syntax;
                    if (const auto* bare = std::get_if<Frontend::NameExpr>(&name); bare && bare->name) handled.insert(bare->name->symbol);
                    if (const auto* path = std::get_if<Frontend::PathExpr>(&name); path && path->segment.name) handled.insert(path->segment.name->symbol);
                }
            }
            const bool insertBody = snippets && !(cursor.nextSameLine &&
                (cursor.following == "(" || cursor.following == "{" || cursor.following == "=>" || cursor.following == "|"));
            std::size_t order = 0;
            const auto pattern = [&](std::string label, const Entry* entry, bool payload) {
                if (!matches(label)) return;
                const auto insertion = insertBody ? label + (payload ? "($1) {$0}" : " {$0}") : label;
                candidates.push_back({std::move(label), insertion, entry ? entry->signature : std::string{}, entry,
                    {}, entry ? 20u : 14u, entry ? Variant : Keyword, insertBody, false, false, false, order++});
            };
            for (const auto ref : failures ? *failures : table->variants) if (const auto* entry = declarations.find(ref, true)) {
                const auto name = declarations.text(entry->name);
                const auto symbol = session.names.find(name);
                if (!symbol || !handled.contains(*symbol)) pattern(name, entry, entry->variantPayload.has_value());
            }
            if (!otherwise) pattern("else", nullptr, false);
            return true;
        }

        inline bool constraintItems() {
            for (const auto& node : ast.decls) {
                const auto* params = std::visit([](const auto& decl) -> const Frontend::ComptimeParameterList* {
                    if constexpr (requires { decl.comptimeParameters; }) return decl.comptimeParameters ? &*decl.comptimeParameters : nullptr;
                    else if constexpr (requires { decl.parameters; }) {
                        using P = std::remove_cvref_t<decltype(decl.parameters)>;
                        if constexpr (std::is_same_v<P, std::optional<Frontend::ComptimeParameterList>>)
                            return decl.parameters ? &*decl.parameters : nullptr;
                    }
                    return nullptr;
                }, node.syntax);
                if (!params || !containsCursor(params->at.source)) continue;
                for (const auto& param : params->items)
                    if (param.constraint && containsCursor(ast.types[param.constraint->index].source)) {
                        typePosition = constraintPosition = true;
                        return true;
                    }
            }
            return false;
        }

        inline bool traitContext() const {
            if (cursor.previous == "trait") return true;
            for (const auto& node : ast.decls) {
                if (!containsCursor(node.source)) continue;
                if (const auto* alias = std::get_if<Frontend::AliasDecl>(&node.syntax); alias && alias->trait
                    && containsCursor(ast.types[alias->target.index].source)) return true;
                if (const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&node.syntax); impl
                    && std::ranges::any_of(impl->trait, [&](const auto& segment) { return marked(segment.name); })) return true;
            }
            return false;
        }

        enum class ScopePosition { Top, Type, Enum, Trait, Implementation, Body };
        struct CompletionContext {
            ScopePosition scope = ScopePosition::Top;
            bool statement = false, loop = false, valueBreak = false, generator = false, otherwise = false, unwrapHandler = false;
            const Frontend::ComptimeParameterList* parameters = nullptr;
        };

        inline CompletionContext context() const {
            CompletionContext context;
            std::optional<Frontend::TypeID> result;
            std::optional<std::size_t> callableName;
            std::optional<Frontend::ExprID> lambdaValue;
            std::size_t inner = 0;
            for (const auto& node : ast.decls) {
                const auto choose = [&](SourceRange range, ScopePosition scope) {
                    if (!containsCursor(range) || range.begin < inner) return false;
                    context.scope = scope;
                    context.parameters = nullptr;
                    inner = range.begin;
                    return true;
                };
                if (const auto* type = std::get_if<Frontend::TypeDecl>(&node.syntax); type && choose(type->body.at.source, ScopePosition::Type))
                    if (type->parameters) context.parameters = &*type->parameters;
                if (const auto* en = std::get_if<Frontend::EnumDecl>(&node.syntax); en && choose(en->body.at.source, ScopePosition::Enum))
                    context.otherwise = cursor.previous == "," &&
                        (en->body.members.empty() || cursor.begin < ast.decls[en->body.members.front().index].source.begin)
                        && std::ranges::none_of(en->body.variants, [&](const auto& element) {
                            const auto* failure = std::get_if<Frontend::FailureSection>(&element);
                            return failure && failure->at.source.begin < cursor.begin;
                        });
                if (const auto* trait = std::get_if<Frontend::TraitDecl>(&node.syntax)) choose(trait->body.at.source, ScopePosition::Trait);
                if (const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&node.syntax))
                    choose(impl->body.at.source, ScopePosition::Implementation);
                const auto body = callableStatement(node.syntax);
                if (!body || !choose(ast.stmts[body->index].source, ScopePosition::Body)) continue;
                callableName.reset();
                if (const auto* fn = std::get_if<Frontend::FunctionDecl>(&node.syntax)) {
                    result = fn->result;
                    if (fn->name) callableName = fn->name->at.source.begin;
                }
                if (const auto* op = std::get_if<Frontend::OperatorDecl>(&node.syntax)) result = op->result;
                context.statement = std::holds_alternative<Frontend::BlockStmt>(ast.stmts[body->index].syntax);
            }
            if (context.scope != ScopePosition::Body) return context;
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&node.syntax); lambda && containsCursor(bodyRange(lambda->body))
                    && node.source.begin >= inner) {
                    inner = node.source.begin;
                    result = lambda->result;
                    callableName.reset();
                    lambdaValue = Frontend::ExprID{i};
                    context.statement = std::holds_alternative<Frontend::StmtID>(lambda->body);
                }
            }
            context.generator = result && std::holds_alternative<Frontend::IteratorType>(ast.types[result->index].syntax);
            const auto iterates = [](const Frontend::TypeTable& table, ID type) {
                const auto& callable = table[table.valueType(type)];
                return (callable.form == Frontend::TypeForm::Function || callable.form == Frontend::TypeForm::Closure)
                    && !callable.parts.empty() && table[callable.parts.front()].form == Frontend::TypeForm::Iterator;
            };
            if (callableName)
                if (const auto value = bindings.find(*callableName); value != bindings.end())
                    context.generator |= iterates(session.types.table, value->second);
            if (lambdaValue) {
                const auto value = fact(*lambdaValue);
                context.generator |= iterates(value.types->table, value.type());
            }
            context.statement = cursor.statementBoundary && context.statement;
            std::set<std::size_t> discarded;
            for (const auto& statement : ast.stmts) {
                if (statement.source.begin < inner) continue;
                if (statement.source.begin == cursor.begin && !std::holds_alternative<Frontend::ExpressionBodyStmt>(statement.syntax))
                    context.statement = true;
                if (const auto* loop = std::get_if<Frontend::ForStmt>(&statement.syntax))
                    context.loop |= containsCursor(ast.stmts[loop->body.index].source);
                if (const auto* branch = std::get_if<Frontend::IfStmt>(&statement.syntax)) {
                    if (!branch->otherwise && (cursor.previous == ";" || cursor.previous == "}"))
                        context.otherwise |= ast.stmts[branch->thenBranch.index].source.end == cursor.previousEnd;
                    if (branch->label) context.valueBreak |= containsCursor(statement.source);
                }
                if (const auto* expr = std::get_if<Frontend::ExpressionStmt>(&statement.syntax))
                    discarded.insert(expr->expression.index);
            }
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                if (node.source.begin < inner) continue;
                if (const auto* branch = std::get_if<Frontend::IfExpr>(&node.syntax)) {
                    context.valueBreak |= containsCursor(bodyRange(branch->thenBranch)) || containsCursor(bodyRange(branch->otherwise));
                    context.otherwise |= bodyRange(branch->thenBranch).end == cursor.previousEnd;
                }
                if (const auto* match = std::get_if<Frontend::MatchExpr>(&node.syntax))
                    context.valueBreak |= containsCursor(match->body.at.source) && (match->label || !discarded.contains(i));
                if (const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&node.syntax)) {
                    if (unwrap->handler.block) context.valueBreak |= containsCursor(ast.stmts[unwrap->handler.block->index].source);
                    context.unwrapHandler |= cursor.previous == "else" && unwrap->handler.at.source.begin == cursor.begin;
                }
            }
            return context;
        }

        inline void completeUnwrap() {
            const auto handler = cursor.begin + std::string_view("else ").size();
            for (const auto& node : ast.exprs) {
                const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&node.syntax);
                if (!unwrap || unwrap->handler.at.source.begin != handler) continue;
                const auto operand = fact(unwrap->operand);
                const auto& types = operand.types->table;
                const auto type = types.valueType(operand.type());
                bool applicable = types[type].form == Frontend::TypeForm::Nullable;
                if (const auto* table = members(types, type); table && table->enumeration) {
                    applicable = std::ranges::any_of(table->blocks, [&](const auto& block) {
                        const auto& en = std::get<Frontend::EnumDecl>(astFor(block.file).decls[block.declaration.index].syntax);
                        return std::ranges::any_of(en.body.variants, [](const auto& variant) {
                            return std::holds_alternative<Frontend::FailureSection>(variant);
                        });
                    });
                }
                if (applicable) simple("else", 14);
                return;
            }
        }

        inline void keywords(const CompletionContext& at) {
            const auto rank = at.scope == ScopePosition::Top || at.scope == ScopePosition::Body ? Keyword : TypeKeyword;
            const auto add = [&](std::initializer_list<std::string_view> names) {
                for (const auto name : names) simple(std::string(name), 14, {}, {}, rank);
            };
            if (constraintPosition) { add({"type", "enum", "trait"}); return; }
            if (traitPosition) return;
            if (at.scope == ScopePosition::Top) {
                if (typePosition && cursor.nextSameLine && cursor.following != ";") return;
                add({"import", "export", "public", "private", "type", "enum", "trait", "if"});
                if (!ast.module) simple("module", 14);
                return;
            }
            if (at.scope != ScopePosition::Body) {
                if (typePosition && cursor.nextSameLine && cursor.following != "}" && cursor.following != ";") return;
                if (at.scope != ScopePosition::Implementation) add({"public", "private"});
                add({"op"});
                if (at.scope == ScopePosition::Type || at.scope == ScopePosition::Enum) add({"trait", "dup"});
                if (at.otherwise) simple("else", 14, "else:", {}, rank);
                return;
            }
            if (at.otherwise) simple("else", 14);
            if (typePosition) return;
            add({"if", "match", "true", "false", "dup"});
            if (at.statement) {
                add({"for", "return", "type", "trait"});
                if (at.loop) add({"continue"});
                if (at.loop || at.valueBreak) add({"break"});
                if (at.generator) add({"yield"});
            } else if (at.unwrapHandler) {
                add({"return"});
                if (at.loop) add({"break", "continue"});
            }
        }

        inline void namesInScope(bool takes, bool grants, const CompletionContext& at) {
            std::set<Symbol, Frontend::SymbolOrder> localNames;
            for (const auto& [symbol, target] : names.cursorBindings) {
                const auto* entry = declarations.find(target);
                if (!entry && target.binding)
                    if (const auto payload = payloads.find(target.binding->begin); payload != payloads.end()) entry = &payload->second;
                if (!entry) continue;
                ID typed = Frontend::TypeTable::deferred;
                if (expectedTypes == definitions) {
                    if (auto type = definitionBindings.find(entry->name.begin); type != definitionBindings.end()) typed = type->second;
                } else if (auto type = bindings.find(entry->name.begin); type != bindings.end()) typed = type->second;
                const auto last = candidates.size();
                const auto rank = denotesType(*entry) && entry->kind != Kind::TypeParameter ? Own : Local;
                const bool byName = denotesType(*entry) && (rank == Own || typePosition || traitPosition || declarationStart);
                const auto order = byName ? 0 : std::numeric_limits<std::size_t>::max() - entry->name.begin;
                add(word(symbol), entry, rank, {}, {}, true, grants, typed, order);
                if (candidates.size() != last) {
                    if (takes) candidates.back().detail += " (parameter takes ownership)";
                }
                localNames.insert(symbol);
            }
            if (declarationStart && at.parameters) for (const auto& param : at.parameters->items) {
                if (!param.name || !localNames.insert(param.name->symbol).second) continue;
                add(word(param.name->symbol), declarations.find(param.name->at.source), Local);
            }
            for (const auto* entries : {&scope().names, &scope().imports})
                for (const auto& [symbol, binding] : *entries) {
                    if (localNames.contains(symbol)) continue;
                    add(word(symbol), binding, entries == &scope().names ? Own : Imported);
                }
        }

        inline void builtinTypes(const CompletionContext& at) {
            if (traitPosition) return;
            const auto add = [&](std::string_view name) {
                simple(std::string(name), 22, {}, {}, Builtin, 0, traitRequirement && satisfiesTrait(TypeIdentity{std::string(name)}));
            };
            for (const auto name : Frontend::detail::integerSuffixes) add(name);
            for (const auto name : Frontend::detail::floatSuffixes) add(name);
            add("bool");
            add("void");
            if (!traitRequirement && ((at.scope == ScopePosition::Top && declarationStart)
                || (at.scope == ScopePosition::Body && (at.statement || cursor.declarationHead)))) simple("auto", 22, {}, {}, Builtin);
        }

        inline std::string modulePath(Frontend::ModuleID id) const {
            std::string path;
            for (auto next = std::optional{id}; next; next = session.graph.modules[next->index].parent) {
                const auto& part = session.graph.modules[next->index];
                if (part.name) path.insert(0, word(*part.name) + ":");
            }
            return path;
        }

        inline std::optional<Edit> addImport(std::string_view prefix, std::string_view name) const {
            std::size_t insert = 0;
            bool hasImport = false;
            const auto bytes = cursor.original.bytes();
            const std::string newline = bytes.contains("\r\n") ? "\r\n" : "\n";
            if (ast.module) {
                const auto finish = cursor.originalOffset(ast.module->at.source.end);
                const auto remaining = llvm::StringRef(bytes.substr(finish)).ltrim();
                insert = remaining.starts_with(";") ? bytes.size() - remaining.size() + 1 : finish;
            }
            std::string path = std::string(prefix);
            if (!path.empty() && path.back() == ':') path.pop_back();
            const auto merge = [&](this const auto& merge, const Frontend::ImportBranch& branch, const std::string& base) -> std::optional<Edit> {
                if (const auto* group = std::get_if<Frontend::ImportGroup>(&branch.syntax)) {
                    if (base == path && group->errors.empty()) {
                        if (group->branches.size() == 1) {
                            if (const auto* leaf = std::get_if<Frontend::ImportName>(&group->branches.front().syntax)) {
                                const auto at = cursor.originalOffset(leaf->at.source.end);
                                return Edit{at, at, ", " + std::string(name)};
                            }
                        }
                        const auto at = cursor.originalOffset(group->at.source.begin) + 1;
                        return Edit{at, at, std::string(name) + (group->branches.empty() ? "" : ", ")};
                    }
                    for (const auto& child : group->branches) if (auto edit = merge(child, base)) return edit;
                }
                if (const auto* leaf = std::get_if<Frontend::ImportName>(&branch.syntax);
                    leaf && !leaf->path.empty() && leaf->errors.empty()) {
                    auto parent = base;
                    for (std::size_t i = 0; i + 1 < leaf->path.size(); ++i)
                        parent += ":" + word(leaf->path[i].symbol);
                    const auto& last = leaf->path.back();
                    if (leaf->children.empty() && parent == path) {
                        const auto first = cursor.originalOffset(last.at.source.begin);
                        const auto end = cursor.originalOffset(leaf->at.source.end);
                        const auto original = cursor.original.bytes().substr(first, end - first);
                        return Edit{first, end, "{" + std::string(original) + ", " + std::string(name) + "}"};
                    }
                    parent += ":" + word(last.symbol);
                    for (const auto& child : leaf->children) if (auto edit = merge(child, parent)) return edit;
                }
                return {};
            };
            for (const auto& node : ast.decls) {
                const auto* import = std::get_if<Frontend::ImportDecl>(&node.syntax);
                if (!import || import->reexport) continue;
                hasImport = true;
                insert = std::max(insert, cursor.originalOffset(node.source.end));
                if (!import->tail || import->alias || import->cImport || import->module || import->root.empty()) continue;
                std::string root;
                for (const auto& segment : import->root) {
                    if (!root.empty()) root += ':';
                    root += word(segment.symbol);
                }
                if (auto edit = merge(*import->tail, root)) return edit;
            }
            const auto emptyLine = [](llvm::StringRef text) { return text.ltrim(" \t").starts_with("\n") || text.ltrim(" \t").starts_with("\r\n"); };
            const auto nextLine = [&](std::size_t offset) {
                const auto line = bytes.find('\n', offset);
                return line == bytes.npos ? bytes.size() : line + 1;
            };
            if (!insert) {
                // Only detach a leading banner that is separated from the first declaration.
                for (std::size_t start = 0; start < bytes.size();) {
                    const auto text = llvm::StringRef(bytes.substr(start)).ltrim(" \t");
                    if (text.starts_with("///") || text.starts_with("/**")) break;
                    if (text.starts_with("//")) start = nextLine(start);
                    else if (text.starts_with("/*")) {
                        const auto absolute = bytes.size() - text.size();
                        const auto close = bytes.find("*/", absolute + 2);
                        if (close == bytes.npos) break;
                        const auto finish = close + 2;
                        const auto line = nextLine(finish);
                        if (!llvm::StringRef(bytes.substr(finish, line - finish)).trim().empty()) break;
                        start = line;
                    } else {
                        if (start && emptyLine(text)) insert = nextLine(start);
                        break;
                    }
                }
            }
            std::string before;
            if (hasImport || ast.module) {
                const auto end = nextLine(insert);
                auto tail = llvm::StringRef(bytes.substr(insert, end - insert)).ltrim(" \t\r\n");
                if (end > insert && (tail.empty() || tail.starts_with("//"))) insert = end;
                if (insert && bytes[insert - 1] != '\n') before += newline;
                if (!hasImport) {
                    if (emptyLine(bytes.substr(insert))) insert = nextLine(insert);
                    else before += newline;
                }
            }
            std::string text = before + "import " + std::string(prefix) + std::string(name) + ";" + newline;
            if (insert < bytes.size() && !emptyLine(bytes.substr(insert))) text += newline;
            return Edit{insert, insert, std::move(text)};
        }

        inline void autoImports() {
            if (cursor.prefix.empty()) { incomplete = true; return; }
            std::map<std::string, std::pair<std::string, Binding>, std::less<>> available;
            for (std::size_t i = 0; i < session.graph.modules.size(); ++i) {
                if (check) check();
                const Frontend::ModuleID id{i};
                if (id == scope().module || i == 0) continue;
                const auto path = modulePath(id);
                const auto& module = session.graph.modules[i];
                for (const auto& [symbol, bindings] : module.exports) {
                    const auto label = word(symbol);
                    if (!matches(label) || scope().imports.contains(symbol) || scope().names.contains(symbol) ||
                        names.cursorBindings.contains(symbol) || path.empty()) continue;
                    const auto looked = module.lookupPathStep(symbol, false, true);
                    const auto* binding = std::get_if<Binding>(&looked);
                    if (!binding) continue;
                    const auto [entry, fresh] = available.try_emplace(label, path, *binding);
                    if (!fresh && std::tuple{path.size(), path} < std::tuple{entry->second.first.size(), entry->second.first})
                        entry->second = {path, *binding};
                }
            }
            for (const auto& [label, found] : available)
                add(label, found.second, Unimported, addImport(found.first, label), found.first.substr(0, found.first.size() - 1));
        }

        inline void templates(const CompletionContext& context) {
            if (!snippets || typePosition || traitPosition) return;
            const auto snippet = [&](std::string label, std::string insertion) {
                if (matches(label)) candidates.push_back({std::move(label), std::move(insertion), {}, nullptr, {}, 15, Keyword, true});
            };
            if (context.scope == ScopePosition::Body) {
                const bool statement = context.statement;
                const std::string_view expressionEnd = statement && !cursor.followedBy(";") ? "};$0" : "}$0";
                if (statement) {
                    snippet("for condition", "for ${1:true} {\n\t$0\n}");
                    snippet("for declaration", "for auto ${1:value} = ${2:source} {\n\t$0\n}");
                    snippet("for iteration", "for auto ${1:item} in ${2:items} {\n\t$0\n}");
                    snippet("for range", "for ${1:0}..${2:10} {\n\t$0\n}");
                    snippet("for counter", "for usize! ${1:i} = 0; ${1:i} < ${2:count}; ${1:i}++ {\n\t$0\n}");
                    snippet("for infinite", "for {\n\t$0\n}");
                }
                snippet("if condition", "if ${1:true} {\n\t$0\n}");
                snippet("if declaration", "if auto ${1:value} = ${2:source} {\n\t$0\n}");
                snippet("lambda", "[] ${1:void}(${2}) {\n\t$0\n" + std::string(
                    statement && !cursor.followedBy(";") ? "};" : "}"));
                const auto match = [&](const Frontend::NameIndex::TypeMembers& table, std::string subject, std::string label) {
                    std::string arms = "match " + subject + " {";
                    for (auto variant : table.variants)
                        if (const auto* entry = declarations.find(variant, true)) arms += "\n\t" + declarations.text(entry->name) + " {}";
                    arms += "\n";
                    arms += expressionEnd;
                    snippet(std::move(label), std::move(arms));
                };
                if (const auto* table = members(expectedTypes->table, expected); table && table->enumeration)
                    match(*table, "${1:value}", "match variants");
                for (const auto& [name, binding] : names.cursorBindings) {
                    if (!binding.binding) continue;
                    const auto label = "match " + word(name);
                    if (!matches(label)) continue;
                    const auto type = bindings.find(binding.binding->begin);
                    if (type == bindings.end()) continue;
                    if (const auto* table = members(session.types.table, type->second); table && table->enumeration)
                        match(*table, word(name), label);
                }
            } else if (context.scope == ScopePosition::Top && !std::ranges::any_of(ast.decls, [&](const auto& decl) {
                if (!(decl.source.begin < cursor.begin && cursor.begin < decl.source.end)) return false;
                return std::holds_alternative<Frontend::TypeDecl>(decl.syntax) ||
                    std::holds_alternative<Frontend::EnumDecl>(decl.syntax) ||
                    std::holds_alternative<Frontend::TraitDecl>(decl.syntax) ||
                    std::holds_alternative<Frontend::TraitImplementationDecl>(decl.syntax);
            })) {
                snippet("type", "type ${1:Value} {\n\t$0\n}");
                snippet("enum", "enum ${1:Choice} {\n\t${2:First}$0\n}");
                snippet("trait", "trait ${1:Trait} {\n\t$0\n}");
                snippet("trait implementation", "trait ${1:Trait} in ${2:Value} {\n\t$0\n}");
                const auto main = session.names.find("main");
                if (!ast.module && (!main || !scope().names.contains(*main)))
                    snippet("main", "i32 main() {\n\t$0\n\treturn 0;\n}");
            }
        }

        inline CursorResult emit() {
            CursorResult response;
            json::Array items;
            std::set<std::tuple<unsigned, std::string, std::string>> used;
            const bool preferNamed = traitRequirement || (!typePosition && hover.complete(expected, expectedTypes->table));
            const auto order = [&](const Candidate& candidate) {
                const auto group = candidate.rank == Unimported ? 3 : candidate.compatible ? 0 : candidate.kind == 10 && preferNamed ? 1 : 2;
                return std::tuple{!candidate.label.starts_with(cursor.prefix), group, candidate.rank, candidate.order, std::string_view(candidate.label)};
            };
            std::ranges::sort(candidates, [&](const Candidate& a, const Candidate& b) {
                return std::tuple{order(a), a.kind, std::string_view(a.detail)} < std::tuple{order(b), b.kind, std::string_view(b.detail)};
            });
            for (const auto& item : candidates) {
                if (!used.emplace(item.kind, item.label, item.separateImport ? item.detail : "").second) continue;
                const auto [caseMismatch, group, rank, ordinal, label] = order(item);
                json::Object edit{{"range", range(cursor.original, cursor.begin, cursor.end)}, {"newText", item.insertion}};
                json::Object value{{"label", item.label}, {"kind", item.kind}, {"detail", item.detail},
                    {"sortText", std::format("{}{}{:02}{:020}{}", static_cast<unsigned>(caseMismatch), group, rank, ordinal, label)},
                    {"textEdit", std::move(edit)}};
                if (item.snippet) value["insertTextFormat"] = 2;
                if (labelDetails && !item.module.empty()) value["labelDetails"] = json::Object{{"description", item.module}};
                if (item.call) value["command"] = json::Object{{"title", "Show Parameter Hints"}, {"command", "editor.action.triggerParameterHints"}};
                if (item.import) value["additionalTextEdits"] = json::Array{json::Object{
                    {"range", range(cursor.original, item.import->begin, item.import->end)}, {"newText", item.import->text}}};
                if (item.entry) {
                    auto docs = hover.documentation(item.entry->documentation.value_or(item.entry->name));
                    if (!docs.empty()) {
                        value["data"] = json::Object{{"index", response.documentation.size()}};
                        response.documentation.push_back(std::move(docs));
                    }
                }
                items.push_back(std::move(value));
            }
            response.value = json::Object{{"isIncomplete", incomplete}, {"items", std::move(items)}};
            return response;
        }

        inline CursorResult readCursor() {
            if (!cursor.valid) return cursor.signatures ? CursorResult{} : emit();
            types();
            branches.build();
            if (session.genericDefinitions) {
                definitions = &session.genericDefinitions->types;
                for (auto id : session.genericDefinitions->bodies)
                    for (const auto& binding : definitions->instances[id].declarations)
                        if (binding.site.file == ast.file) definitionBindings[binding.site.begin] = binding.type;
            }
            if (cursor.completingUnwrap) {
                completeUnwrap();
                return emit();
            }
            const auto call = callSite();
            const auto args = parameters(call);
            const auto state = progress(call, args);
            if (trigger == "<" && (!call.comptime || call.arguments.begin + 1 != cursor.offset)) return emit();
            if (cursor.recoveredAngle && !call.comptime) return {nullptr, {}, true};
            if (cursor.signatures) return {signature(call, args, state), {}};
            if (trigger == "{") {
                runtimeExpected(call, state.active);
                initializerItems();
                return emit();
            }
            if (cursor.compiler) {
                for (const auto& item : Frontend::compilerIdentifiers) simple(std::string(item.root), 14, {}, std::string(item.meaning));
                return emit();
            }
            if (cursor.path) {
                auto preceding = llvm::StringRef(cursor.original.bytes().substr(0, cursor.begin)).rtrim();
                preceding.consume_back(":");
                const auto root = preceding.rfind('#');
                if (root != llvm::StringRef::npos && Frontend::compilerModule(preceding.substr(root).str())) {
                    for (const auto& item : Frontend::compilerIdentifiers)
                        if (item.root == preceding.substr(root).str() && !item.member.empty())
                            simple(std::string(item.member), 14, {}, std::string(item.meaning));
                    return emit();
                }
            }
            if (imports()) return emit();
            traitPosition = traitContext();
            for (const auto& use : names.uses) if (use.range.begin == cursor.begin && use.name && word(*use.name) == cursor.marker) {
                marker = use.node;
                break;
            }
            if (marker) {
                if (const auto* id = std::get_if<Frontend::ExprID>(&*marker)) {
                    const auto& node = ast.exprs[id->index].syntax;
                    if (const auto* member = std::get_if<Frontend::MemberExpr>(&node); member && marked(member->member.name)) {
                        memberItems(*member);
                        return emit();
                    }
                    if (const auto* path = std::get_if<Frontend::PathExpr>(&node); cursor.path && path && marked(path->segment.name)) {
                        pathItems(path->base);
                        return emit();
                    }
                    const auto value = fact(*id);
                    expected = value.value->expected;
                    expectedTypes = value.types;
                }
                if (const auto* id = std::get_if<Frontend::TypeID>(&*marker)) {
                    if (const auto* path = std::get_if<Frontend::PathType>(&ast.types[id->index].syntax); cursor.path && path && marked(path->segment.name)) {
                        pathItems(path->base);
                        return emit();
                    }
                    typePosition = !cursor.detachedPath;
                }
            }
            if (cursor.previous == "." || cursor.previous == "->" || cursor.path) return emit();
            const auto at = context();
            declarationStart = at.scope != ScopePosition::Body && (cursor.previous.empty() || cursor.statementBoundary
                || cursor.previous == "public" || cursor.previous == "private" || cursor.previous == "export"
                || cursor.previous == ":" || (at.scope == ScopePosition::Enum && cursor.previous == ","));
            const bool constraint = !call.comptime && constraintItems();
            if (!call.comptime && !constraint && !cursor.detachedPath && !(at.scope == ScopePosition::Enum && (at.otherwise || cursor.previous == "{"))
                && (names.cursorIntroducesName || declarations.find(SourceRange{ast.file, cursor.begin, cursor.begin}))) return emit();
            runtimeExpected(call, state.active);
            if (initializerItems()) return emit();
            if (matchItems()) return emit();
            if (call.comptime && state.active < args.size() && call.entry && call.entry->comptime) {
                const auto& arg = call.entry->comptime->items[state.active];
                const auto category = arg.category ? word(*arg.category) : "";
                const auto file = arg.at.source.file;
                const auto* parameter = arg.name ? declarations.find(arg.name->at.source) : nullptr;
                if (arg.constraint && parameter && parameter->kind == Kind::TypeParameter && !parameter->valueParameter)
                    traitRequirement = {file, *arg.constraint};
                declarationStart = false;
                typePosition = traitRequirement || category == "type" || category == "enum";
                traitPosition = arg.category && word(*arg.category) == "trait";
                if (!typePosition && !traitPosition && arg.constraint) {
                    if (definitions && !definitionBindings.empty()) expectedTypes = definitions;
                    expected = writtenValueType(file, *arg.constraint, *expectedTypes);
                }
            }
            if (!call.comptime && !constraintPosition && at.statement && (!cursor.nextSameLine || cursor.following == ";" || cursor.following == "}"))
                typePosition = false;
            for (std::size_t i = 0; i < args.size(); ++i)
                if (!state.supplied.contains(i) && args[i].name && !cursor.followedBy(":=")) {
                    const auto name = word(*args[i].name) + " :=";
                    simple(name, 10, name + ' ', args[i].label, typePosition ? TypeNamed : Named);
                }
            if (!typePosition && !traitPosition && hover.complete(expected, expectedTypes->table)) {
                if (const auto* known = members(expectedTypes->table, expected); known && known->enumeration)
                    for (std::size_t i = 0; i < known->variants.size(); ++i)
                        if (const auto* entry = declarations.find(known->variants[i], true))
                            add(declarations.text(entry->name), entry, Variant, {}, {}, true, false, {}, i);
            }
            namesInScope(state.active < args.size() && args[state.active].takes,
                state.active < args.size() && args[state.active].grants, at);
            builtinTypes(at);
            if (!call.comptime) {
                keywords(at);
                if (ast.module && !constraintPosition) simple("module", 9, cursor.followedBy(":") ? "module" : "module:");
                templates(at);
            }
            autoImports();
            return emit();
        }
    };

#ifdef AOO_DEBUG
    inline json::Object cursorTypeSnapshot(const Boot::AnalysisSession& session, Frontend::FileID file, std::size_t at, bool full) {
        const auto& tree = session.index->files.at(file)->ast;
        json::Array bodies, facts;
        std::set<std::size_t> selected;
        for (std::size_t i = 0; i < tree.decls.size(); ++i) {
            const auto body = callableStatement(tree.decls[i].syntax);
            if (!body) continue;
            const auto source = tree.stmts[body->index].source;
            if (!full && !(source.begin <= at && at < source.end)) continue;
            bodies.push_back(json::Array{i, source.begin, source.end});
            selected.insert(i);
        }
        const auto encode = [&](std::size_t expr, const auto& table, const auto& typed, std::optional<std::size_t> body, bool symbolic) {
            if (typed.type <= Frontend::TypeTable::inferred && typed.expected <= Frontend::TypeTable::inferred) return;
            const auto source = tree.exprs[expr].source;
            facts.push_back(json::Array{body ? json::Value(*body) : json::Value(nullptr), expr, source.begin, source.end, table.spelling(typed.type),
                table.spelling(typed.expected), static_cast<unsigned>(typed.category), symbolic});
        };
        const auto& ordinary = session.types.files.at(file).expressions;
        for (std::size_t i = 0; i < ordinary.size(); ++i) encode(i, session.types.table, ordinary[i], {}, false);
        if (session.genericDefinitions) {
            const auto& definitions = *session.genericDefinitions;
            for (auto id : definitions.bodies) {
                const auto& instance = definitions.types.instances[id];
                if (instance.source.file != file || !selected.contains(instance.declaration.index)) continue;
                for (const auto& [expr, typed] : instance.expressions)
                    encode(expr, definitions.types.table, typed, instance.declaration.index, true);
            }
        }
        return json::Object{{"bodies", std::move(bodies)}, {"facts", std::move(facts)}};
    }
#endif

    inline CursorResult analyzeCursor(const Program& program, const WorkspaceInputs& frozen, const std::string& uri,
        const json::Object* where, CursorQueryKind kind, bool snippets, bool markdown, bool labelDetails, std::string_view trigger,
        const std::filesystem::path& executable, Boot::HeaderCache& headers, llvm::function_ref<void()> check, bool recoverAngles = true) {
        const auto& document = frozen.documents.at(uri);
        const Frontend::SourceFile original(0, {}, *document.text);
        const auto at = byteOffset(original, where);
        if (!at) return {};
        const bool signatures = kind == CursorQueryKind::Signature;
        const bool full = kind == CursorQueryKind::AllTypes;
        const bool inspect = full || kind == CursorQueryKind::TypesAtCursor;
        CursorText cursor(document, *at, signatures, recoverAngles && !inspect);
        if (!inspect && !cursor.valid) return signatures ? CursorResult{} : CursorResult{json::Object{{"isIncomplete", false}, {"items", json::Array{}}}};
        if (kind == CursorQueryKind::Completion && trigger.empty()) cursor.completingUnwrap = cursor.canInsertUnwrap();
        auto documents = frozen.documents;
        auto& rewritten = documents.at(uri);
        if (!inspect) rewritten.text = std::make_shared<const std::string>(cursor.replacement());
        Boot::PathIdentities identities;
        auto inputs = WorkspaceInputs::freeze(documents, &identities);
        auto options = program.options;
        if (!document.identity) options.literals = {*rewritten.text};
        std::optional<Boot::AnalysisSession::Cursor> query;
        std::map<Frontend::FileID, std::string> uris;
        Boot::AnalysisSession session(options, executable, program.input->paths, inputs.edits, &headers, &identities, check,
            [&](const auto& source, const auto* path) {
                const auto* open = path ? inputs.openURI(*path, identities) : &uri;
                if (open) uris.emplace(source.id(), *open);
                if ((open && *open == uri) || (document.identity && path && document.identity->sameFile(identities.get(*path)))) {
                    query = Boot::AnalysisSession::Cursor{source.id(), inspect ? *at : cursor.begin + (cursor.completingUnwrap ? std::string_view("else ").size() : 0),
                        cursor.cImport ? std::optional<std::string_view>{cursor.prefix} : std::nullopt, !inspect};
                    uris.insert_or_assign(source.id(), uri);
                }
            });
        if (!query) return {};
        session.analyze(Boot::Stage::Types, false, full, {}, {}, check, false, nullptr, full ? nullptr : &*query);
        if (!session.index || session.types.stopped || !session.types.files.contains(query->file)) return {};
#ifdef AOO_DEBUG
        if (inspect) return {cursorTypeSnapshot(session, query->file, *at, full), {}};
#endif
        const auto source = std::ranges::find_if(session.syntax, [&](const auto& file) { return file.source.id() == query->file; });
        if (source == session.syntax.end()) return {};
        SourceLocations locations{inputs, session, uri, identities, std::move(uris)};
        const Declarations declarations(session);
        const auto bits = llvm::Triple(options.target).getArchPointerBitWidth();
        auto result = CursorQuery(declarations, locations, *source, cursor, snippets, markdown, labelDetails, trigger, bits, check).readCursor();
        if (result.retryWithoutAngles)
            return analyzeCursor(program, frozen, uri, where, kind, snippets, markdown, labelDetails, trigger, executable, headers, check, false);
        return result;
    }
} // namespace AOO::LSP