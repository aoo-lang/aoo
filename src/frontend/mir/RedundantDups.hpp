#pragma once

#include "mir.hpp"
#include "resolve/NameIndex.hpp"

namespace AOO::Frontend::MIR {
    inline DiagnosticEdit removeDup(SourceRange keyword, std::string_view source) {
        const auto separates = [](char byte) { return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r'; };
        const bool separated = keyword.begin == 0 || separates(source[keyword.begin - 1])
            || std::string_view("([{,;").contains(source[keyword.begin - 1]);
        if (separated) {
            while (keyword.end < source.size() && (source[keyword.end] == ' ' || source[keyword.end] == '\t')) ++keyword.end;
            return {keyword, ""};
        }
        // Keep or insert whitespace when removing a word between operators.
        // For example, `x+dup+y` must keep the two `+` tokens separate.
        return {keyword, keyword.end < source.size() && !separates(source[keyword.end]) ? " " : ""};
    }

    inline void publishRedundantDups(Program& program, const NameIndex& index, const Interner& names,
        const ProgramTypes& types) {
        auto candidates = std::move(program.redundantDups);
        std::set<FileID> files;
        for (const auto& [at, redundant] : candidates) if (redundant) files.insert(at.file);
        if (files.empty()) return;

        std::vector<SourceRange> errors;
        const auto collect = [&](const std::vector<Diagnostic>& diagnostics) {
            for (const auto& diagnostic : diagnostics)
                if (diagnostic.severity == DiagnosticSeverity::Error && files.contains(diagnostic.range.file))
                    errors.push_back(diagnostic.range);
        };
        collect(types.diagnostics);
        collect(program.diagnostics);
        std::ranges::sort(errors);
        std::vector<SourceRange> covered;
        for (const auto& at : errors) {
            if (!covered.empty() && covered.back().file == at.file && covered.back().end >= at.begin)
                covered.back().end = std::max(covered.back().end, at.end);
            else covered.push_back(at);
        }
        const auto valid = [&](SourceRange at) {
            const auto next = std::ranges::upper_bound(covered, std::pair{at.file, at.begin}, {},
                [](SourceRange item) { return std::pair{item.file, item.end}; });
            return next == covered.end() || next->file != at.file || next->begin >= at.end;
        };

        for (auto file : files) {
            const auto& input = *index.files.at(file);
            const auto& expressions = input.ast.exprs;
            std::set<std::size_t> removable;
            for (std::size_t i = 0; i < expressions.size(); ++i) {
                const auto& node = expressions[i];
                if (const auto found = candidates.find(node.source); std::holds_alternative<PrefixExpr>(node.syntax)
                    && found != candidates.end() && found->second && valid(node.source)) removable.insert(i);
            }
            const auto inner = [&](std::size_t i) {
                auto operand = std::get<PrefixExpr>(expressions[i].syntax).operand.index;
                while (const auto* group = std::get_if<GroupExpr>(&expressions[operand].syntax)) operand = group->expression.index;
                return operand;
            };
            std::set<std::size_t> nested;
            for (auto i : removable) if (const auto next = inner(i); removable.contains(next)) nested.insert(next);
            for (auto i : removable) {
                if (nested.contains(i)) continue;
                const auto first = expressions[i].source.begin;
                auto last = first;
                std::vector<DiagnosticEdit> edits;
                for (auto next = i; removable.contains(next); next = inner(next)) {
                    const auto& node = expressions[next];
                    const auto& op = std::get<PrefixExpr>(node.syntax);
                    const auto word = names.text(op.operation);
                    if (word != "dup" || !input.sourceBytes.substr(node.source.begin).starts_with(word)) break;
                    last = node.source.begin + word.size();
                    edits.push_back(removeDup({file, node.source.begin, last}, input.sourceBytes));
                }
                if (edits.empty()) continue;
                program.diagnostics.push_back({"own.redundant-dup", "This `dup` is redundant because its operand is a prvalue.",
                    {file, first, last}, {}, DiagnosticSeverity::Warning, {}, {}, {{"Remove redundant `dup`", std::move(edits), true}}});
            }
        }
    }
} // namespace AOO::Frontend::MIR