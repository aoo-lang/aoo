#pragma once

#include <charconv>
#include <cstddef>
#include <map>
#include <ostream>
#include <string_view>
#include <vector>

#include "dump.hpp"
#include "types/semanticTypes.hpp"

namespace AOO::Debug {
    struct TypesWriter {
        std::ostream& output;

        struct PackBoundary {
            std::size_t slot, start, length;
        };

        inline void writeConversions(const std::vector<Frontend::ImplicitConversion>& conversions) {
            output << '[';
            for (std::size_t i = 0; i < conversions.size(); ++i) {
                const auto& step = conversions[i];
                if (i) output << ',';
                output << "{\"kind\":\"" << step.kind << "\",\"target\":" << step.target.index << '}';
            }
            output << ']';
        }

        inline void writeExpression(std::size_t index, Frontend::SourceRange range, const Frontend::TypedExpression& expr) {
            output << "{\"index\":" << index << ",\"begin\":" << range.begin << ",\"end\":" << range.end << ",\"type\":" << expr.type.index;
            if (expr.category != Frontend::ValueCategory::Unknown) output << ",\"category\":\"" << (expr.category == Frontend::ValueCategory::Place ? "place" : "prvalue") << '"';
            if (!expr.conversions.empty()) {
                output << ",\"conversions\":";
                writeConversions(expr.conversions);
            }
            if (expr.exit) { output << ",\"exit\":"; writeControl(*expr.exit); }
            if (expr.target) {
                output << ",\"target\":";
                writeTarget(*expr.target);
            }
            if (expr.comparisonReversed) output << ",\"comparisonReversed\":true";
            if (expr.equalityOperator) {
                output << ",\"equalityTarget\":";
                writeTarget(*expr.equalityOperator);
            }
            if (expr.equalityInstance) output << ",\"equalityInstance\":" << *expr.equalityInstance;
            if (expr.equalityReversed) output << ",\"equalityReversed\":true";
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
            if (!expr.forwardedFailures.empty()) {
                output << ",\"forwardedFailures\":[";
                for (std::size_t i = 0; i < expr.forwardedFailures.size(); ++i) {
                    const auto& branch = expr.forwardedFailures[i];
                    if (i) output << ',';
                    output << "{\"variant\":";
                    writeTarget(branch.variant);
                    output << ",\"payload\":" << branch.payload.index << ",\"conversions\":";
                    writeConversions(branch.conversions);
                    output << '}';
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
            if (expr.expected != Frontend::TypeTable::deferred) output << ",\"expected\":" << expr.expected.index;
            if (expr.instance) output << ",\"instance\":" << *expr.instance;
            if (expr.packElement) output << ",\"packElement\":" << *expr.packElement;
            if (!expr.foldPatterns.empty()) {
                output << ",\"foldPatterns\":[";
                bool first = true;
                for (const auto& path : expr.foldPatterns) {
                    if (!first) output << ',';
                    first = false;
                    writeExpansionPath(path);
                }
                output << ']';
            }
            output << '}';
        }

        inline void writeTarget(Frontend::DeclarationRef ref) {
            output << "{\"fileID\":" << ref.file << ",\"index\":" << ref.declaration.index << ",\"declarator\":" << ref.declarator;
            if (ref.fieldElement) output << R"(,"fieldElement":)" << *ref.fieldElement;
            output << '}';
        }

        inline void writeControl(Frontend::ControlTarget target) {
            std::visit(
                [&](auto node) {
                    output << "{\"category\":\"" << decltype(node)::category << "\",\"index\":" << node.index << '}';
                },
                target.node
            );
        }

        inline void writeStatements(const std::map<std::size_t, Frontend::TypedStatement>& statements) {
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

        inline void writeDeclarations(const std::vector<Frontend::TypedBinding>& declarations, const Frontend::Interner& names) {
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

        inline void writePackBoundaries(std::string_view name, const std::vector<PackBoundary>& packs) {
            if (packs.empty()) return;
            output << ",\"" << name << "\":[";
            for (std::size_t i = 0; i < packs.size(); ++i) {
                if (i) output << ',';
                const auto [slot, start, length] = packs[i];
                output << "{\"slot\":" << slot << ",\"start\":" << start << ",\"length\":" << length << '}';
            }
            output << ']';
        }

        inline void writeArguments(const std::vector<Frontend::SemanticTypeID>& arguments, const Frontend::TypeTable& table) {
            std::vector<PackBoundary> packs;
            std::size_t count = 0;
            const auto writeArgument = [&](Frontend::SemanticTypeID argument) {
                if (count++) output << ',';
                output << argument.index;
            };
            output << ",\"arguments\":[";
            for (std::size_t slot = 0; slot < arguments.size(); ++slot) {
                const auto argument = arguments[slot];
                const auto& type = table[argument];
                if (type.form == Frontend::TypeForm::Pack) {
                    packs.push_back({slot, count, type.parts.size()});
                    for (const auto element : type.parts) writeArgument(element);
                } else writeArgument(argument);
            }
            output << ']';
            writePackBoundaries("argumentPacks", packs);
        }

        inline void writeRuntimePacks(const Frontend::FunctionInstance& instance, const Frontend::AST& ast) {
            const auto* fn = std::get_if<Frontend::FunctionDecl>(&ast.decls[instance.declaration.index].syntax);
            if (!fn) return;
            std::vector<PackBoundary> packs;
            std::size_t next = 0;
            for (std::size_t slot = 0; slot < fn->parameters.items.size(); ++slot) {
                const auto start = next;
                while (next < instance.parameterSlots.size() && instance.parameterSlots[next] == slot) ++next;
                if (fn->parameters.items[slot].pack) packs.push_back({slot, start, next - start});
            }
            writePackBoundaries("runtimePacks", packs);
        }

        inline void writeInstanceBody(const auto& body, const Frontend::AST& ast, const Frontend::Interner& names) {
            output << ',';
            writeDeclarations(body.declarations, names);
            writeStatements(body.statements);
            output << ",\"expressions\":[";
            bool first = true;
            for (const auto& [index, expr] : body.expressions) {
                if (!first) output << ',';
                first = false;
                writeExpression(index, ast.exprs[index].source, expr);
            }
            output << ']';
        }

        inline void writeExpansionPath(const Frontend::ExpansionPath& path) {
            output << '[';
            bool first = true;
            for (const auto& [site, element] : path) {
                if (!first) output << ',';
                first = false;
                output << "{\"site\":" << site << ",\"element\":" << element << '}';
            }
            output << ']';
        }

        inline void writeExpansions(const std::map<Frontend::ExpansionPath, Frontend::TypedExpansion>& expansions, const Frontend::AST& ast, const Frontend::Interner& names) {
            if (expansions.empty()) return;
            output << ",\"expansions\":[";
            bool first = true;
            for (const auto& [path, expansion] : expansions) {
                if (!first) output << ',';
                first = false;
                output << "{\"path\":";
                writeExpansionPath(path);
                writeInstanceBody(expansion, ast, names);
                output << '}';
            }
            output << ']';
        }

        inline void writeReflections(const Frontend::ProgramTypes& program, Frontend::FileID file) {
            output << R"(,"reflections":[)";
            bool first = true;
            if (const auto found = program.reflections.find(file); found != program.reflections.end())
                for (const auto& [at, facts] : found->second) for (const auto& fact : facts) {
                    if (!first) output << ',';
                    first = false;
                    output << R"({"begin":)" << at.begin << R"(,"end":)" << at.end
                        << R"(,"kind":")" << (fact.item.empty() ? "handle" : Frontend::reflectionKindName(fact.kind))
                        << R"(","owner":)" << fact.owner.index << R"(,"type":)" << fact.type.index;
                    if (fact.space) {
                        const auto space = *fact.space == Frontend::ReflectionSpace::Type ? "type"
                            : *fact.space == Frontend::ReflectionSpace::Enum ? "enum" : "trait";
                        output << R"(,"namespace":")" << space << '"';
                    }
                    if (!fact.item.empty()) {
                        output << R"(,"item":)";
                        writeJSONString(output, fact.item);
                    }
                    if (fact.value) output << R"(,"value":)" << fact.value->index;
                    if (fact.length) output << R"(,"length":)" << *fact.length;
                    if (const auto& selected = fact.selection) {
                        output << R"(,"handle":{"kind":")" << Frontend::handleKindName(selected->kind)
                            << R"(","ordinal":)" << selected->ordinal << R"(,"type":)" << selected->memberType.index;
                        if (selected->member) { output << R"(,"member":)"; writeTarget(*selected->member); }
                        if (selected->argument) output << R"(,"argument":)" << selected->argument->index;
                        if (selected->voidContract) output << R"(,"voidContract":true)";
                        output << '}';
                    }
                    output << '}';
                }
            output << ']';
        }

        inline void write(const Frontend::SourceFile& source, const Frontend::AST& ast, const Frontend::ProgramTypes& program, const Frontend::Interner& names) {
            const auto& file = program.files.at(ast.file);
            output << "{\"file\":";
            writeJSONString(output, source.path());
            output << ",\"fileID\":" << ast.file << ",\"types\":[";
            for (std::size_t i = 0; i < program.table.size(); ++i) {
                if (i) output << ',';
                const auto& entry = program.table[Frontend::SemanticTypeID{i}];
                output << "{\"id\":" << i << ",\"spelling\":";
                writeJSONString(output, program.table.spelling({i}));
                if (const auto it = program.enums.find(Frontend::SemanticTypeID{i}); it != program.enums.end()) {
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
            writeReflections(program, ast.file);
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
                    << instance.signature.index;
                if (program.pointerForwarding.contains(i)) output << ",\"forwarding\":\"trait-pointer\"";
                else if (program.forwarding.contains(i)) output << ",\"forwarding\":\"enum\"";
                writeArguments(instance.arguments, program.table);
                writeRuntimePacks(instance, ast);
                writeInstanceBody(instance, ast, names);
                writeExpansions(instance.expansions, ast, names);
                output << '}';
            }
            output << "]}\n";
        }
    };
} // namespace AOO::Debug