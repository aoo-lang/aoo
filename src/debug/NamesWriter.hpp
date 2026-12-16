#pragma once

#include <algorithm>
#include <ostream>
#include <string_view>
#include <variant>
#include <vector>

#include "dump.hpp"
#include "resolve/names.hpp"

namespace AOO::Debug {
    struct NamesWriter {
        std::ostream& output;
        const CImports& headers;

        inline void write(const SourceFile& file, const FileNames& names, const Interner& interner) {
            std::vector<const NameUse*> ordered;
            for (const auto& use : names.uses) ordered.push_back(&use);
            std::stable_sort(
                ordered.begin(),
                ordered.end(),
                [](const auto* left, const auto* right) {
                    return left->range.begin < right->range.begin;
                }
            );
            output << "{\"file\":";
            writeJSONString(output, file.path());
            output << ",\"fileID\":" << file.id() << ",\"uses\":[";
            bool first = true;
            for (const auto* use : ordered) {
                if (!first) output << ',';
                first = false;
                output << "{\"name\":";
                if (use->name) writeJSONString(output, interner.text(*use->name));
                else output << "null";
                output << ",\"begin\":" << use->range.begin << ",\"end\":" << use->range.end;
                std::visit(
                    [&](auto id) {
                        output << ",\"node\":{\"category\":";
                        writeJSONString(output, id.category);
                        output << ",\"index\":" << id.index << '}';
                    },
                    use->node
                );
                if (use->declarator) output << ",\"inDeclarator\":" << *use->declarator;
                output << ",\"status\":";
                writeJSONString(output, statusName(use->target.status));
                if (!use->target.kind.empty()) {
                    output << ",\"kind\":";
                    writeJSONString(output, use->target.kind);
                }
                if (use->target.binding) writeLocation("binding", *use->target.binding);
                if (use->expansion) writeLocation("expansion", *use->expansion);
                if (use->target.outsideLambda) writeLocation("outsideLambda", *use->target.outsideLambda);
                if (use->target.identity) std::visit([&](auto target) { writeIdentity(target, interner); }, *use->target.identity);
                output << '}';
            }
            output << "]}\n";
        }

    private:
        inline void writeLocation(std::string_view key, SourceRange at) {
            output << ',';
            writeJSONString(output, key);
            output << ":{\"fileID\":" << at.file << ",\"begin\":" << at.begin << ",\"end\":" << at.end << '}';
        }
        static inline std::string_view statusName(NameStatus status) {
            switch (status) {
                case NameStatus::None: return "none";
                case NameStatus::Local: return "local";
                case NameStatus::Declaration: return "declaration";
                case NameStatus::Import: return "import";
                case NameStatus::Builtin: return "builtin";
                case NameStatus::Deferred: return "deferred";
                case NameStatus::Error: return "error";
            }
            return {};
        }
        inline void writeIdentity(DeclarationRef decl, const Interner&) {
            output
                << ",\"declaration\":{\"fileID\":"
                << decl.file
                << ",\"index\":"
                << decl.declaration.index
                << ",\"declarator\":"
                << decl.declarator;
            if (auto origin = headers.origins.find({decl.file, decl.declaration.index}); origin != headers.origins.end()) {
                output << ",\"file\":";
                writeJSONString(output, origin->second.file);
                output << ",\"line\":" << origin->second.line << ",\"column\":" << origin->second.column;
            }
            output << '}';
        }
        inline void writeIdentity(ModuleID module, const Interner&) {
            output << ",\"moduleID\":" << module.index;
        }
        inline void writeIdentity(CDeclaration item, const Interner& interner) {
            output << ",\"moduleID\":" << item.module.index << ",\"cName\":";
            writeJSONString(output, interner.text(item.name));
        }
        inline void writeIdentity(CKeywordType keyword, const Interner&) {
            output << ",\"cName\":";
            writeJSONString(output, keyword.name);
        }
    };
} // namespace AOO