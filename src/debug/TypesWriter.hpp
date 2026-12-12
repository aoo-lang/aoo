#pragma once

#include <charconv>
#include <cstddef>
#include <map>
#include <ostream>
#include <vector>

#include "dump.hpp"
#include "types/semanticTypes.hpp"

namespace AOO::Debug {
    struct TypesWriter {
        std::ostream& output;

        inline void writeExpression(std::size_t index, SourceRange range, const TypedExpression& expr) {
            output << "{\"index\":" << index << ",\"begin\":" << range.begin << ",\"end\":" << range.end << ",\"type\":" << expr.type.index;
            if (expr.category != ValueCategory::Unknown) output << ",\"category\":\"" << (expr.category == ValueCategory::Place ? "place" : "prvalue") << '"';
            if (!expr.conversions.empty()) {
                output << ",\"conversions\":[";
                for (std::size_t i = 0; i < expr.conversions.size(); ++i) {
                    const auto& step = expr.conversions[i];
                    if (i) output << ',';
                    output << "{\"kind\":\"" << step.kind << "\",\"target\":" << step.target.index << '}';
                }
                output << ']';
            }
            if (expr.exit) { output << ",\"exit\":"; writeControl(*expr.exit); }
            if (expr.target) {
                output << ",\"target\":";
                writeTarget(*expr.target);
            }
            if (!expr.receiver.empty()) output << ",\"receiver\":\"" << expr.receiver << '"';
            if (!expr.builtin.empty()) output << ",\"builtin\":\"" << expr.builtin << '"';
            if (expr.condition) { output << ",\"condition\":"; writeTarget(*expr.condition); }
            if (!expr.patterns.empty()) {
                output << ",\"patterns\":[";
                for (std::size_t i = 0; i < expr.patterns.size(); ++i) {
                    const auto& pattern = expr.patterns[i];
                    if (i) output << ',';
                    output << "{\"pattern\":" << pattern.pattern.index << ",\"arm\":" << pattern.arm;
                    if (pattern.variant) { output << ",\"variant\":"; writeTarget(*pattern.variant); }
                    if (pattern.binding) output
                        << ",\"binding\":{\"begin\":"
                        << pattern.binding->begin
                        << ",\"end\":"
                        << pattern.binding->end
                        << ",\"type\":"
                        << pattern.payload.index
                        << '}';
                    output << '}';
                }
                output << ']';
            }
            if (!expr.failures.empty()) {
                output << ",\"failures\":[";
                for (std::size_t i = 0; i < expr.failures.size(); ++i) {
                    if (i) output << ',';
                    writeTarget(expr.failures[i]);
                }
                output << ']';
            }
            if (expr.compileTimeBranch) output << ",\"compileTimeBranch\":" << (*expr.compileTimeBranch ? "true" : "false");
            if (expr.constantBits) {
                char bits[16];
                const auto converted = std::to_chars(bits, bits + sizeof(bits), *expr.constantBits, 16);
                output << ",\"constantBits\":\"0x";
                output.write(bits, converted.ptr - bits);
                output << '"';
            }
            if (expr.stringSliceLength) output << ",\"stringSliceLength\":" << *expr.stringSliceLength;
            if (expr.expected != TypeTable::deferred) output << ",\"expected\":" << expr.expected.index;
            if (expr.instance) output << ",\"instance\":" << *expr.instance;
            output << '}';
        }

        inline void writeTarget(DeclarationRef ref) {
            output << "{\"fileID\":" << ref.file << ",\"index\":" << ref.declaration.index << ",\"declarator\":" << ref.declarator << '}';
        }

        inline void writeControl(ControlTarget target) {
            std::visit(
                [&](auto node) {
                    output << "{\"category\":\"" << decltype(node)::category << "\",\"index\":" << node.index << '}';
                },
                target.node
            );
        }

        inline void writeStatements(const std::map<std::size_t, TypedStatement>& statements) {
            output << ",\"statements\":[";
            bool first = true;
            for (const auto& [id, stmt] : statements) {
                if (!first) output << ',';
                first = false;
                output << "{\"index\":" << id << ",\"type\":" << stmt.type.index;
                if (stmt.iterator) output << ",\"iterator\":" << stmt.iterator->index;
                if (stmt.target) { output << ",\"target\":"; writeControl(*stmt.target); }
                output << '}';
            }
            output << ']';
        }

        inline void writeDeclarations(const std::vector<TypedBinding>& declarations, const Interner& names) {
            output << "\"declarations\":[";
            for (std::size_t i = 0; i < declarations.size(); ++i) {
                if (i) output << ',';
                const auto& decl = declarations[i];
                output << "{\"name\":";
                writeJSONString(output, names.text(decl.name));
                output << ",\"begin\":" << decl.site.begin << ",\"end\":" << decl.site.end << ",\"type\":" << decl.type.index << '}';
            }
            output << ']';
        }

        inline void write(const SourceFile& source, const AST& ast, const ProgramTypes& program, const Interner& names) {
            const auto& file = program.files.at(ast.file);
            output << "{\"file\":";
            writeJSONString(output, source.path());
            output << ",\"fileID\":" << ast.file << ",\"types\":[";
            for (std::size_t i = 0; i < program.table.entries.size(); ++i) {
                if (i) output << ',';
                const auto& entry = program.table.entries[i];
                output << "{\"id\":" << i << ",\"spelling\":";
                writeJSONString(output, program.table.spelling({i}));
                if (const auto it = program.enums.find(SemanticTypeID{i}); it != program.enums.end()) {
                    output << ",\"tagType\":" << it->second.tag.index << ",\"discriminants\":[";
                    bool first = true;
                    for (const auto& [variant, value] : it->second.discriminants) {
                        if (!first) output << ',';
                        first = false;
                        output << "{\"variant\":";
                        writeTarget(variant);
                        output << ",\"value\":\"" << value << "\"}";
                    }
                    output << ']';
                }
                if (entry.declaration)
                    output << ",\"declaration\":{\"fileID\":" << entry.declaration->first << ",\"index\":" << entry.declaration->second << '}';
                output << '}';
            }
            output << "],";
            writeDeclarations(file.declarations, names);
            writeStatements(file.statements);
            output << ",\"expressions\":[";
            for (std::size_t i = 0; i < file.expressions.size(); ++i) {
                if (i) output << ',';
                writeExpression(i, ast.exprs[i].source, file.expressions[i]);
            }
            output << "],\"instances\":[";
            bool first = true;
            for (std::size_t i = 0; i < program.instances.size(); ++i) {
                const auto& instance = program.instances[i];
                if (instance.source.file != ast.file) continue;
                if (!first) output << ',';
                first = false;
                output
                    << "{\"id\":"
                    << i
                    << ",\"declaration\":"
                    << instance.declaration.index
                    << ",\"signature\":"
                    << instance.signature.index
                    << ",\"arguments\":[";
                for (std::size_t j = 0; j < instance.arguments.size(); ++j) {
                    if (j) output << ',';
                    output << instance.arguments[j].index;
                }
                output << "],";
                writeDeclarations(instance.declarations, names);
                writeStatements(instance.statements);
                output << ",\"expressions\":[";
                for (const auto& [index, expr] : instance.expressions) {
                    if (index != instance.expressions.begin()->first) output << ',';
                    writeExpression(index, ast.exprs[index].source, expr);
                }
                output << "]}";
            }
            output << "]}\n";
        }
    };
} // namespace AOO::Debug