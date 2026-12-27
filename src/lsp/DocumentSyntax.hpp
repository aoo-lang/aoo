#pragma once

#include "Navigation.hpp"

namespace AOO::LSP {
    struct DocumentSyntax {
        const Boot::AnalysisSession::Syntax& syntax;
        Navigation& result;
        const std::map<Frontend::NodeID, Frontend::CSTKind>& semanticRoles;
        const Frontend::FileNames& names;
        std::map<std::size_t, Frontend::SourceRange> expansionLabels{};

        struct Bounds {
            const Frontend::CSTLeaf* first = nullptr;
            const Frontend::CSTLeaf* last = nullptr;
        };

        std::vector<Bounds> bounds{syntax.parsed.nodes.size()};
        std::vector<bool> covered = std::vector<bool>(syntax.lexed.tokens.size());

        inline std::string_view text(Frontend::SourceRange at) const {
            return result.source.bytes().substr(at.begin, at.end - at.begin);
        }

        inline void addOccurrence(Frontend::SourceRange at, Frontend::CSTKind role = Frontend::CSTKind::Token, std::string_view spelling = {}) {
            if (spelling.empty()) spelling = text(at);
            Navigation::HighlightGroup group{role, spelling};
            result.symbols[group].push_back(at);
            result.symbolSites.push_back({at, std::move(group)});
        }

        inline void addOperatorName(Frontend::SourceRange at) {
            std::string name;
            std::vector<Frontend::SourceRange> fragments;
            const auto& tokens = syntax.lexed.tokens;
            for (auto it = std::ranges::lower_bound(tokens, at.begin, {}, [](const auto& token) { return token.range.begin; });
                 it != tokens.end() && it->range.begin < at.end; ++it) {
                auto part = it->range;
                part.end = std::min(part.end, at.end);
                const auto spelling = text(part);
                if (name == "op" && (spelling == "if" || spelling == "in")) name += ' ';
                name += spelling;
                if (!fragments.empty() && text({part.file, fragments.back().end, part.begin}).find_first_not_of(" \t") == std::string_view::npos)
                    fragments.back().end = part.end;
                else fragments.push_back(part);
            }
            for (auto part : fragments) addOccurrence(part, Frontend::CSTKind::OperatorName, name);
        }

        inline Frontend::CSTKind role(std::string_view spelling, Frontend::CSTKind parent) const {
            using K = Frontend::CSTKind;
            if (parent == K::FoldExpansion || parent == K::TraitFoldExpansion) return parent;
            // Group spellings with one grammatical use together. For the
            // overloaded spellings, normalize equivalent productions first.
            if (spelling == "type" || spelling == "trait" || spelling == "enum" || spelling == "module") {
                if (spelling == "module" && (parent == K::NamedType || parent == K::NameExpression || parent == K::ReExport))
                    return K::ModuleDecl;
                if (parent == K::PathExpression || parent == K::QualifiedType) return K::PathExpression;
                if (parent == K::IteratorForHead || parent == K::ComptimeParameter) return K::ComptimeParameter;
                if (parent == K::InlineTraitImpl) return K::TraitImpl;
                switch (parent) {
                    case K::TypeDecl: case K::TypeAlias: case K::TypeOf:
                    case K::TraitDecl: case K::TraitAlias: case K::TraitImpl:
                    case K::EnumDecl: case K::ModuleDecl: case K::ImportDecl: return parent;
                    default: return K::Error;
                }
            }
            if (spelling == "if" || spelling == "in" || spelling == "as" || spelling == "else") {
                switch (parent) {
                    case K::DeclCondition: case K::IfStmt: case K::IfExpression:
                    case K::IterationExpression: case K::IteratorForHead: case K::TraitImpl: case K::TraitQueryExpression:
                    case K::AliasedBinding: case K::ImportDecl: case K::ImportBranch: case K::ConversionExpression: case K::EnumDecl:
                    case K::FailureSection: case K::MatchArm: case K::UnwrapExpression:
                        return parent == K::ImportDecl || parent == K::ImportBranch ? K::AliasedBinding : parent;
                    default: return K::Error;
                }
            }
            if (spelling == "<" || spelling == ">") {
                if (parent == K::ComptimeArguments || parent == K::ComptimeParameters) return K::ComptimeArguments;
                return parent == K::ComparisonExpression ? parent : K::Error;
            }
            if (spelling == "~") {
                if (parent == K::Parameter || parent == K::CallableParameter || parent == K::Receiver) return K::Parameter;
                return parent == K::PrefixExpression || parent == K::Destructor || parent == K::PartialVoid ? parent : K::Error;
            }
            if (spelling == "!") {
                if (parent == K::Receiver || parent == K::Destructor || parent == K::Destructuring) return K::MutableType;
                return parent == K::MutableType || parent == K::PostfixExpression || parent == K::PrefixExpression ? parent : K::Error;
            }
            if (spelling == "|" || spelling == "&") {
                if (parent == K::BinaryExpression || parent == K::PrefixExpression || parent == K::MatchArm
                    || parent == K::TraitUnion || parent == K::TraitIntersection || parent == K::UnwrapHandler) return parent;
                return K::Error;
            }
            if (spelling == "=" || spelling == ":=") {
                if (parent == K::IfHead || parent == K::UnwrapHead) return K::Declarator;
                return parent == K::File ? K::Error : parent;
            }
            if (spelling == "=>") {
                if (parent == K::UnwrapHandler) return K::MatchArm;
                return parent == K::ExpressionBody || parent == K::LambdaExpression || parent == K::MatchArm ? parent : K::Error;
            }
            if (spelling == ".." || spelling == "..=") {
                if (parent == K::RangeForHead || parent == K::SliceExpression) return K::RangeExpression;
                return parent == K::RangeExpression || parent == K::RangeType ? parent : K::Error;
            }
            if (spelling == "...") {
                if (parent == K::Parameter || parent == K::ComptimeParameter) return K::ComptimeParameter;
                return parent == K::Hole || parent == K::PackExpansion || parent == K::ExpansionStmt || parent == K::Spread ? parent : K::Error;
            }
            if (spelling == "auto") {
                if (parent == K::ArrayType || parent == K::ArrayOrSliceType) return K::ArrayType;
                if (parent == K::Argument || parent == K::NamedArgument) return K::Argument;
                if (parent == K::ComptimeArgument || parent == K::NamedComptimeArgument) return K::ComptimeArgument;
                if (parent == K::PositionalInitializer || parent == K::RepeatInitializer) return K::PositionalInitializer;
                return parent == K::BuiltinType || parent == K::DupDecl || parent == K::Destructuring ? parent : K::Error;
            }
            if (spelling == "void") {
                if (parent == K::BuiltinType || parent == K::LiteralExpression || parent == K::Destructuring || parent == K::DupDecl) return parent;
                return K::Error;
            }
            if (spelling == "self") {
                if (parent == K::Receiver || parent == K::Destructor) return K::Receiver;
                return parent == K::PartialVoid || parent == K::LiteralExpression ? parent : K::Error;
            }
            if (spelling == "public" || spelling == "private")
                return parent == K::VisibilitySection ? parent : K::Member;
            if (spelling == "dup") return parent == K::DupDecl || parent == K::PrefixExpression ? parent : K::Error;
            if (spelling == "export") return parent == K::ReExport ? parent : K::Export;
            if (spelling == "for") return parent == K::EnumDecl ? parent : K::ForStmt;
            if (spelling == "match") return parent == K::UnwrapHandler ? parent : K::MatchExpression;
            if (spelling == "*" || spelling == "+" || spelling == "-" || spelling == "^" || spelling == ".") {
                if (parent == K::PointerType || parent == K::PrefixExpression || parent == K::BinaryExpression
                    || parent == K::ImportWildcard || parent == K::BuiltinType || parent == K::PartialVoid || parent == K::MemberExpression) return parent;
                return K::Error;
            }
            return K::Token;
        }

        inline void addToken(Frontend::SourceRange at, Frontend::TokenKind kind, Frontend::CSTKind parent = Frontend::CSTKind::Error) {
            const auto spelling = text(at);
            switch (kind) {
                case Frontend::TokenKind::Identifier: case Frontend::TokenKind::CompilerIdentifier:
                    addOccurrence(at);
                    return;
                case Frontend::TokenKind::Label:
                    if (const auto found = expansionLabels.find(at.begin); found != expansionLabels.end())
                        addOccurrence(at, Frontend::CSTKind::PackSelection, std::to_string(found->second.begin));
                    else if (parent != Frontend::CSTKind::PackSelection && parent != Frontend::CSTKind::PackExpansion
                        && parent != Frontend::CSTKind::ExpansionStmt
                        && parent != Frontend::CSTKind::FoldExpansion && parent != Frontend::CSTKind::TraitFoldExpansion) addOccurrence(at);
                    return;
                case Frontend::TokenKind::Operator: case Frontend::TokenKind::Keyword:
                    break;
                case Frontend::TokenKind::Punctuation:
                    if (spelling == ":=" || spelling == "=>") break;
                    return;
                default: return;
            }
            if (spelling == "module" && parent == Frontend::CSTKind::ReExport)
                result.highlights.try_emplace(at.begin, Navigation::Highlight{at, SymbolKind::Keyword});
            const auto tokenRole = role(spelling, parent);
            // The editor pairs these delimiters with their own endpoints.
            if (tokenRole != Frontend::CSTKind::ComptimeArguments) addOccurrence(at, tokenRole);
        }

        inline void addBrackets(const Frontend::CSTLeaf& open, const Frontend::CSTLeaf& close, Frontend::CSTKind role) {
            // Both halves use the same group. A contiguous empty pair has a
            // single range so either bracket selects the whole construct.
            if (open.range.end == close.range.begin)
                addOccurrence({open.range.file, open.range.begin, close.range.end}, role, "[]");
            else {
                addOccurrence(open.range, role, "[]");
                addOccurrence(close.range, role, "[]");
            }
        }

        inline Bounds collect(Frontend::NodeID id, bool insideCompound = false, Frontend::CSTKind parent = Frontend::CSTKind::Error) {
            using K = Frontend::CSTKind;
            const auto& node = syntax.parsed.nodes[id];
            if (node.leaf) {
                const auto& leaf = *node.leaf;
                covered[leaf.token] = true;
                if (!insideCompound) addToken(leaf.range, syntax.lexed.tokens[leaf.token].kind, parent);
                return bounds[id] = {&leaf, &leaf};
            }
            const auto inferred = semanticRoles.find(id);
            auto syntaxRole = inferred == semanticRoles.end() ? node.kind : inferred->second;
            if (node.kind == K::Export && std::ranges::any_of(node.children, [&](Frontend::NodeID child) {
                return syntax.parsed.nodes[child].kind == K::ReExport;
            })) syntaxRole = K::ReExport;
            const bool reference = node.kind == K::OperatorName && !node.children.empty()
                && syntax.parsed.nodes[node.children.front()].leaf.has_value();
            Bounds span, declarationName, brackets;
            bool declarationNameClosed = false;
            for (auto child : node.children) {
                const auto& part = syntax.parsed.nodes[child];
                const auto* leaf = part.leaf ? &*part.leaf : nullptr;
                bool namePart = false;
                if (leaf) {
                    const auto spelling = text(leaf->range);
                    if (spelling == "[") brackets.first = leaf;
                    else if (spelling == "]") brackets.last = leaf;
                    if (node.kind == K::OperatorDecl) {
                        if (!declarationName.first && spelling == "op") {
                            declarationName.first = declarationName.last = leaf;
                            namePart = true;
                        }
                        else if (declarationName.first && !declarationNameClosed && spelling != "=>" && spelling != ";") {
                            declarationName.last = leaf;
                            namePart = true;
                        }
                    }
                    if ((node.kind == K::PathExpression || node.kind == K::QualifiedType) && spelling == "op") namePart = true;
                }
                if (declarationName.first && !leaf && part.kind != K::Missing) declarationNameClosed = true;
                auto entry = collect(child, insideCompound || reference || namePart, syntaxRole);
                if (!entry.first) continue;
                if (!span.first) span.first = entry.first;
                span.last = entry.last;
            }
            if (!insideCompound && reference && span.first && span.first->token) {
                const auto& op = syntax.lexed.tokens[span.first->token - 1];
                if (text(op.range) == "op") addOperatorName({op.range.file, op.range.begin, span.last->range.end});
            }
            if (!insideCompound && declarationName.first) {
                const Frontend::SourceRange at{declarationName.first->range.file, declarationName.first->range.begin, declarationName.last->range.end};
                if (declarationName.first != declarationName.last) addOperatorName(at);
                else addOccurrence(at, K::OperatorDecl);
            }
            if (!insideCompound && brackets.first && brackets.last && brackets.first->range.end <= brackets.last->range.begin) {
                if (syntaxRole == K::ArrayOrSliceType) syntaxRole = node.children.size() == 3 ? K::SliceType : K::ArrayType;
                switch (syntaxRole) {
                    case K::ArrayType: case K::SliceType:
                    case K::Destructuring: case K::PositionalInitializerList: case K::CaptureList:
                    case K::MemberBody: case K::ClosureType:
                        addBrackets(*brackets.first, *brackets.last, syntaxRole);
                        break;
                    default: break;
                }
            }
            return bounds[id] = span;
        }

        inline void fold(std::size_t begin, std::size_t end) {
            const auto first = result.source.lineIndex(begin);
            const auto last = result.source.lineIndex(end);
            if (first >= last) return;
            auto& existing = result.folds[first];
            existing = std::max(last, existing);
        }

        inline void regions(Frontend::NodeID id, const Frontend::CSTLeaf* header = nullptr) {
            using K = Frontend::CSTKind;
            const auto& node = syntax.parsed.nodes[id];
            const auto [first, last] = bounds[id];
            if (!first || first == last) return;
            const auto opening = text(first->range);
            const auto closing = text(last->range);
            const bool delimited = (opening == "{" && closing == "}") || (opening == "(" && closing == ")")
                || (opening == "[" && closing == "]") || (opening == "<" && closing == ">");
            auto close = node.kind == K::File ? result.source.bytes().size() : last->range.begin;
            if (opening == "{") {
                // Recovery may put a following top-level declaration inside
                // an error child of the current body.
                for (auto child : node.children) {
                    if (syntax.parsed.nodes[child].kind != K::Error || !bounds[child].first) continue;
                    const auto& at = bounds[child].first->range;
                    const auto word = text(at);
                    if (at.begin == result.source.lineStart(result.source.lineIndex(at.begin))
                        && (word == "type" || word == "trait" || word == "enum" || word == "export"
                            || word == "import" || word == "module")) {
                        close = at.begin;
                        break;
                    }
                }
            }
            if (delimited) {
                auto end = close;
                const auto line = result.source.lineIndex(close);
                const auto lineStart = result.source.lineStart(line);
                if (lineStart && text({first->range.file, lineStart, close}).find_first_not_of(" \t") == std::string_view::npos)
                    end = lineStart - 1;
                fold((header ? header : first)->range.begin, end);
            }
            const Frontend::CSTLeaf* branchHeader = header ? header : first;
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                const auto child = node.children[i];
                const auto kind = syntax.parsed.nodes[child].kind;
                const auto [start, finish] = bounds[child];
                if (!start || (opening == "{" && start->range.begin >= close)) continue;
                if (kind == K::VisibilitySection || kind == K::FailureSection) {
                    auto end = close;
                    for (auto next = i + 1; next < node.children.size(); ++next) {
                        const auto following = node.children[next];
                        auto where = bounds[following].first;
                        if (!where || where->range.begin >= close) continue;
                        const auto category = syntax.parsed.nodes[following].kind;
                        if (category == K::VisibilitySection || (kind == K::FailureSection && category != K::VariantDecl && text(where->range) != ",")) {
                            end = where->range.begin;
                            break;
                        }
                    }
                    if (node.kind == K::File && end == close) fold(start->range.begin, end - 1);
                    else {
                        const auto lineStart = result.source.lineStart(result.source.lineIndex(end));
                        if (lineStart) fold(start->range.begin, lineStart - 1);
                    }
                }
                if ((node.kind == K::IfStmt || node.kind == K::IfExpression) && text(start->range) == "else")
                    branchHeader = start;
                const Frontend::CSTLeaf* childHeader = first;
                if (node.kind == K::Export) childHeader = header ? header : first;
                else if (kind != K::Block && kind != K::MemberBody && kind != K::EnumBody && kind != K::MatchBody) childHeader = nullptr;
                else childHeader = branchHeader;
                if (node.kind == K::File || delimited) childHeader = nullptr;
                regions(child, childHeader);
            }
        }

        inline void comments(Frontend::SourceRange at) {
            auto trivia = text(at);
            for (std::size_t pos = 0; pos < trivia.size();) {
                if (trivia.substr(pos).starts_with("//")) {
                    const auto end = trivia.find_first_of("\r\n", pos);
                    pos = end == std::string_view::npos ? trivia.size() : end + 1;
                }
                else if (trivia.substr(pos).starts_with("/*")) {
                    auto end = trivia.find("*/", pos + 2);
                    if (end == std::string_view::npos) end = trivia.size();
                    fold(at.begin + pos, at.begin + end);
                    pos = std::min(end + 2, trivia.size());
                }
                else ++pos;
            }
        }

        inline void build() {
            for (const auto& use : names.uses)
                if (use.target.kind == "expansion-label" && use.target.binding)
                    expansionLabels.emplace(use.range.begin, *use.target.binding);
            collect(syntax.parsed.root);
            for (std::size_t i = 0; i < covered.size(); ++i) {
                const auto& token = syntax.lexed.tokens[i];
                if (!covered[i]) addToken(token.range, token.kind);
            }
            std::ranges::sort(result.symbolSites, {}, &Frontend::SourceRange::begin);
            for (auto& [name, sites] : result.symbols) std::ranges::sort(sites, {}, &Frontend::SourceRange::begin);
        }

        inline void buildNames() {
            // Bounds and folds never depend on the semantic roles of operators.
            collect(syntax.parsed.root, true);
            regions(syntax.parsed.root);
            for (const auto& token : syntax.lexed.tokens) {
                if (token.kind == Frontend::TokenKind::Identifier) addOccurrence(token.range);
                comments(token.leadingTrivia);
                comments(token.trailingTrivia);
            }
            std::vector<std::size_t> ends;
            for (auto it = result.folds.begin(); it != result.folds.end();) {
                const auto [first, last] = *it;
                while (!ends.empty() && first > ends.back()) ends.pop_back();
                if (!ends.empty() && last > ends.back()) it = result.folds.erase(it);
                else {
                    ends.push_back(last);
                    ++it;
                }
            }
        }
    };
} // namespace AOO::LSP