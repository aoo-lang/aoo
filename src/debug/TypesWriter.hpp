#pragma once

#include <charconv>
#include <cstddef>
#include <ostream>
#include <vector>

#include "dump.hpp"
#include "types/semanticTypes.hpp"

namespace AOO::Debug {
    struct TypesWriter {
        std::ostream& output;

        inline void writeExpression(std::size_t index, SourceRange range, const TypedExpression& expr) {
            output << "{\"index\":" << index << ",\"begin\":" << range.begin << ",\"end\":" << range.end << ",\"type\":" << expr.type.index;
            if (expr.constantBits) {
                char bits[16];
                const auto converted = std::to_chars(bits, bits + sizeof(bits), *expr.constantBits, 16);
                output << ",\"constantBits\":\"0x";
                output.write(bits, converted.ptr - bits);
                output << '"';
            }
            if (expr.expected != TypeTable::deferred) output << ",\"expected\":" << expr.expected.index;
            if (expr.instance) output << ",\"instance\":" << *expr.instance;
            output << '}';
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
                if (entry.declaration)
                    output << ",\"declaration\":{\"fileID\":" << entry.declaration->first << ",\"index\":" << entry.declaration->second << '}';
                output << '}';
            }
            output << "],";
            writeDeclarations(file.declarations, names);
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
                output << "{\"id\":" << i << ",\"declaration\":" << instance.declaration.index << ",\"signature\":" << instance.signature.index
                    << ",\"arguments\":[";
                for (std::size_t j = 0; j < instance.arguments.size(); ++j) {
                    if (j) output << ',';
                    output << instance.arguments[j].index;
                }
                output << "],";
                writeDeclarations(instance.declarations, names);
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