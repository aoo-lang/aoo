#pragma once

#include "AnalysisSession.hpp"

namespace AOO::LSP {
    inline std::string targetVariantSignature(std::string_view type, std::string_view variant) {
        return "(variant) #target:" + std::string(type) + ":" + std::string(variant);
    }

    struct TargetCondition {
        const Frontend::AST& ast;
        const Frontend::Interner& names;
        const Frontend::NameIndex& index;
        const Frontend::FileNames& resolved;
        const Frontend::ProgramTypes& types;

        inline const Frontend::NameIndex::TypeMembers* enumeration(Frontend::SemanticTypeID type) const {
            const auto& shape = types.table[types.table.valueType(type)];
            if (!shape.declaration || !index.files.at(shape.declaration->first)->compilerProvided) return nullptr;
            const auto members = index.members.find(*shape.declaration);
            return members != index.members.end() && members->second.enumeration ? &members->second : nullptr;
        }

        inline std::optional<std::pair<std::string_view, std::string_view>> variant(Frontend::DeclarationRef ref) const {
            const auto& file = *index.files.at(ref.file);
            if (!file.compilerProvided) return {};
            const auto* type = std::get_if<Frontend::EnumDecl>(&file.ast.decls[ref.declaration.index].syntax);
            if (!type || !type->name || ref.declarator >= type->body.variants.size()) return {};
            const auto* item = std::get_if<Frontend::Variant>(&type->body.variants[ref.declarator]);
            if (!item || !item->name) return {};
            return std::pair{names.text(type->name->symbol), names.text(item->name->symbol)};
        }

        static inline void visit(const Boot::AnalysisSession::Syntax& syntax, const Frontend::CompilationTarget& target,
            std::optional<std::size_t> cursor, llvm::function_ref<void(const TargetCondition&)> action) {
            using namespace Frontend;
            const auto& source = syntax.source;
            if (!source.bytes().contains("#target")) return;
            for (const auto& node : syntax.parsed.nodes) {
                if (node.kind != CSTKind::TopLevelIf) continue;
                for (const auto head : node.children) {
                    if (syntax.parsed.nodes[head].kind != CSTKind::IfHead) continue;
                    Interner names;
                    auto condition = detail::ASTLowerer(source, syntax.lexed, syntax.parsed, names).isolatedCondition(head);
                    const auto at = condition.decls.front().source;
                    if ((cursor && (*cursor < at.begin || *cursor >= at.end))
                        || !source.bytes().substr(at.begin, at.end - at.begin).contains("#target")) continue;
                    const SourceFile compiler(source.id() + 1, "<#target>", target.declarations());
                    const ProgramFile units[] = {{std::move(condition), {}, source.path(), &target.flags, &target.options}, target.module(compiler, names)};
                    const auto graph = resolveModules(units, names);
                    const NameIndex index(graph, units, CImports::empty());
                    std::map<FileID, FileNames> resolved;
                    for (const auto& unit : units) resolved.emplace(unit.ast.file, resolveNames(unit, index, names));
                    const auto types = checkTypes(index, resolved, names);
                    action({units[0].ast, names, index, resolved.at(source.id()), types});
                }
            }
        }
    };
} // namespace AOO::LSP