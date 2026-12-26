#pragma once

#include <cstddef>
#include <ostream>
#include <string_view>
#include <type_traits>
#include <variant>

#include "dump.hpp"
#include "source.hpp"
#include "syntax/ast.hpp"

namespace AOO::Debug {
    struct ASTWriter {
        std::ostream& output;

        inline void write(const Frontend::SourceFile& source, const Frontend::AST& ast, const Frontend::Interner& interner) {
            output << "{\"file\":";
            writeJSONString(output, source.path());
            output << ",\"fileID\":" << ast.file << ",\"symbols\":[";
            for (std::size_t index = 0; index < interner.size(); ++index) {
                if (index != 0) output.put(',');
                writeJSONString(output, interner.text(Frontend::Symbol{index}));
            }
            output << "],\"module\":";
            writeValue(ast.module);
            output << ",\"declarations\":";
            writeValue(ast.declarations);
            if (!ast.compilerStatements.empty()) {
                output << ",\"compilerStatements\":";
                writeValue(ast.compilerStatements);
            }
            output << ",\"decls\":";
            writeArena(ast.decls);
            output << ",\"stmts\":";
            writeArena(ast.stmts);
            output << ",\"exprs\":";
            writeArena(ast.exprs);
            output << ",\"types\":";
            writeArena(ast.types);
            output << ",\"patterns\":";
            writeArena(ast.patterns);
            output << "}\n";
        }

    private:
        template <typename T>
        inline void writeValue(const T& value) {
            if constexpr (std::is_same_v<T, Frontend::Symbol>) {
                output << "{\"symbol\":" << value.index << '}';
            }
            else if constexpr (requires { T::category; value.index; }) {
                output << "{\"category\":";
                writeJSONString(output, T::category);
                output << ",\"index\":" << value.index << '}';
            }
            else if constexpr (std::is_same_v<T, Frontend::SourceRange>) {
                output << "{\"fileID\":" << value.file << ",\"begin\":" << value.begin << ",\"end\":" << value.end << '}';
            }
            else if constexpr (std::is_same_v<T, Frontend::TokenKind>) {
                writeJSONString(output, Frontend::tokenKindName(value));
            }
            else if constexpr (std::is_same_v<T, bool>) {
                output << (value ? "true" : "false");
            }
            else if constexpr (std::is_integral_v<T>) {
                output << +value;
            }
            else if constexpr (std::is_convertible_v<T, std::string_view>) {
                writeJSONString(output, value);
            }
            else if constexpr (std::is_same_v<T, std::monostate>) {
                output << "null";
            }
            else if constexpr (requires { std::variant_size<T>::value; }) {
                std::visit([this](const auto& alternative) { writeValue(alternative); }, value);
            }
            else if constexpr (requires { value.has_value(); }) {
                if (value.has_value()) writeValue(*value);
                else output << "null";
            }
            else if constexpr (requires { value.begin(); value.end(); }) {
                output.put('[');
                bool first = true;
                for (const auto& item : value) {
                    if (!first) output.put(',');
                    first = false;
                    writeValue(item);
                }
                output.put(']');
            }
            else {
                output.put('{');
                bool first = true;
                value.visitFields([this, &first](std::string_view name, const auto& field) {
                    if (!first) output.put(',');
                    first = false;
                    writeJSONString(output, name);
                    output.put(':');
                    writeValue(field);
                });
                output.put('}');
            }
        }

        template <typename Arena>
        inline void writeArena(const Arena& arena) {
            output.put('[');
            bool first = true;
            for (const auto& node : arena) {
                if (!first) output.put(',');
                first = false;
                std::visit(
                    [this, &node](const auto& syntax) {
                        output << "{\"kind\":";
                        writeJSONString(output, syntax.kind);
                        output
                            << ",\"origin\":"
                            << node.origin
                            << ",\"begin\":"
                            << node.source.begin
                            << ",\"end\":"
                            << node.source.end
                            << ",\"errors\":";
                        writeValue(node.errors);
                        if (node.selection) {
                            output << ",\"selection\":";
                            writeValue(node.selection);
                        }
                        output << ",\"fields\":";
                        writeValue(syntax);
                        output.put('}');
                    },
                    node.syntax
                );
            }
            output.put(']');
        }
    };
} // namespace AOO::Debug