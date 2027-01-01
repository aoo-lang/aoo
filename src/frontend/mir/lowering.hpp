#pragma once

#include "Lowerer.hpp"

namespace AOO::Frontend::MIR {
    inline Program lower(
        const NameIndex& index,
        const std::map<FileID, FileNames>& resolved,
        const Interner& names,
        const ProgramTypes& types,
        Options options = {},
        std::span<const std::size_t> definitions = {},
        llvm::function_ref<void()> checkpoint = {}
    ) {
        Program program;
        program.cClosures = types.cClosures;
        program.dispatchTables = types.dispatchTables;
        program.globalInitializers = types.globalConstants;
        for (std::size_t i = 0; i < types.table.size(); ++i) {
            if (checkpoint && i % 64 == 0) checkpoint();
            const SemanticTypeID type{i};
            const auto& shape = types.table[types.table.valueType(type)];
            if (shape.form == TypeForm::Array && shape.length) program.aggregateSizes[type] = *shape.length;
            else if (shape.declaration) {
                auto m = index.members.find(*shape.declaration);
                if (m == index.members.end() || (!m->second.complete && shape.parts.empty())) continue;
                if (!m->second.enumeration) program.aggregateSizes[type] = types.fieldsOf(type, m->second.fields).size();
                if (type != types.table.valueType(type) || shape.form != TypeForm::Nominal) continue;
                auto& record = program.records[type];
                if (!m->second.destructors.empty()) {
                    record.destructor = m->second.destructors.front();
                    if (auto it = types.destructorInstances.find(type); it != types.destructorInstances.end()) record.destructorInstance = it->second;
                }
                for (auto ref : types.fieldsOf(type, m->second.fields)) {
                    const auto& f = std::get<FieldDecl>(index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax).fields[ref.declarator];
                    if (!f.name) continue;
                    const auto& decls = types.files.at(ref.file).declarations;
                    auto b = std::ranges::find_if(decls, [&](const auto& d) { return d.site.begin == f.name->at.source.begin; });
                    auto concrete = types.fieldTypes.find({type, ref.file, ref.declaration.index, ref.declarator, ref.fieldElement});
                    record.fields.push_back({ref.fieldKey(names.text(f.name->symbol)), concrete != types.fieldTypes.end() ? concrete->second : b == decls.end() ? TypeTable::deferred : b->type});
                }
                auto e = types.enums.find(type);
                if (e == types.enums.end()) continue;
                record.tag = e->second.tag;
                for (auto ref : m->second.blocks) {
                    const auto* decl = std::get_if<EnumDecl>(&index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax);
                    if (!decl) continue;
                    bool failure = false;
                    for (std::size_t slot = 0; slot < decl->body.variants.size(); ++slot) {
                        auto v = std::get_if<Variant>(&decl->body.variants[slot]);
                        if (!v) { failure = true; continue; }
                        if (!v->name) continue;
                        ref.declarator = slot;
                        auto d = std::ranges::find_if(e->second.discriminants, [&](const auto& pair) { return pair.first == ref; });
                        const auto& payloads = e->second.payloadTypes;
                        auto p = v->payload ? payloads.find({ref.file, v->payload->index}) : payloads.end();
                        record.variants.push_back({
                            ref,
                            std::string(names.text(v->name->symbol)),
                            p == payloads.end() ? TypeTable::deferred : p->second,
                            d == e->second.discriminants.end() ? 0 : d->second,
                            failure
                        });
                    }
                }
            }
        }
        std::set<std::tuple<FileID, std::size_t, std::optional<std::size_t>, ExpansionPath>> lambdas;
        const auto addLambda = [&](DeclarationRef ref, std::optional<std::size_t> instance, ExprID id, const ExpansionPath& path) {
            if (checkpoint) checkpoint();
            if (lambdas.contains({ref.file, id.index, instance, path})) return;
            if (auto child = Lowerer(index, names, types, resolved.at(ref.file), ref, instance, options, program, !definitions.empty(), checkpoint).run(id, path)) {
                lambdas.emplace(ref.file, id.index, instance, path);
                program.functions.push_back(std::move(*child));
            }
        };
        const auto addLambdas = [&](DeclarationRef ref, std::optional<std::size_t> instance, SourceRange range) {
            const auto& ast = index.files.at(ref.file)->ast;
            const auto inOwner = [&](const auto& node) {
                return node.source.begin >= range.begin && node.source.end <= range.end && std::holds_alternative<LambdaExpr>(node.syntax);
            };
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
                if (inOwner(ast.exprs[i])) addLambda(ref, instance, ExprID{i}, {});
            }
            const auto visit = [&](const ExpansionPath& path, const TypedExpansion& expansion) {
                for (const auto& [expr, checked] : expansion.expressions)
                    if (inOwner(ast.exprs[expr])) addLambda(ref, instance, ExprID{expr}, path);
            };
            if (instance) {
                for (const auto& [path, expansion] : types.instances[*instance].expansions) visit(path, expansion);
            } else {
                for (const auto& [key, expansion] : types.fileExpansions)
                    if (key.first == ref.file) visit(key.second, expansion);
            }
        };
        const auto add = [&](DeclarationRef ref, std::optional<std::size_t> instance) {
            if (checkpoint) checkpoint();
            const auto& ast = index.files.at(ref.file)->ast;
            if (index.cImports.external(ref)) return;
            const auto make = [&] { return Lowerer(index, names, types, resolved.at(ref.file), ref, instance, options, program, !definitions.empty(), checkpoint); };
            if (auto fn = make().run()) {
                program.functions.push_back(std::move(*fn));
                addLambdas(ref, instance, ast.decls[ref.declaration.index].source);
            }
        };
        if (!definitions.empty()) {
            for (const auto i : definitions) {
                const auto& body = types.instances[i];
                add({body.source.file, body.declaration}, i);
            }
            if (!options.checkDefinitionOwnership && !options.cleanupFiles) program.functions.clear();
            return program;
        }
        for (auto [file, tree] : index.files)
            for (std::size_t i = 0; i < tree->ast.decls.size(); ++i) add({file, DeclID{i}}, {});
        for (const auto& [file, tree] : index.files) {
            const auto& ast = tree->ast;
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
                const auto& expr = ast.exprs[i];
                if (
                    !std::holds_alternative<LambdaExpr>(expr.syntax)
                    || lambdas.contains({file, i, {}, {}})
                    || types.table[types.files.at(file).expressions[i].type].form != TypeForm::Closure
                ) continue;
                auto owner = std::ranges::find_if(
                    ast.decls,
                    [&](const auto& decl) {
                        return decl.source.begin <= expr.source.begin && expr.source.end <= decl.source.end;
                    }
                );
                if (owner == ast.decls.end()) continue;
                DeclarationRef ref{file, DeclID{static_cast<std::size_t>(owner - ast.decls.begin())}};
                addLambda(ref, {}, ExprID{i}, {});
            }
            for (const auto& [key, expansion] : types.fileExpansions) if (key.first == file)
                for (const auto& [i, checked] : expansion.expressions) if (std::holds_alternative<LambdaExpr>(ast.exprs[i].syntax)) {
                    const auto range = ast.exprs[i].source;
                    const auto owner = std::ranges::find_if(ast.decls, [&](const auto& decl) {
                        return decl.source.begin <= range.begin && range.end <= decl.source.end;
                    });
                    if (owner != ast.decls.end()) addLambda({file, DeclID{static_cast<std::size_t>(owner - ast.decls.begin())}}, {}, ExprID{i}, key.second);
                }
        }
        for (std::size_t i = 0; i < types.instances.size(); ++i) {
            if (checkpoint) checkpoint();
            const auto& instance = types.instances[i];
            const auto firstDiagnostic = program.diagnostics.size();
            const DeclarationRef ref{instance.source.file, instance.declaration};
            const auto& ast = index.files.at(ref.file)->ast;
            const auto& declaration = ast.decls[ref.declaration.index].syntax;
            if (std::holds_alternative<VariableDecl>(declaration) || std::holds_alternative<FieldDecl>(declaration)) {
                addLambdas(ref, i, instance.source);
            } else add(ref, i);
            instance.annotate(program.diagnostics, firstDiagnostic, ast, types.table, names);
        }
        // The same checked default can appear at many call sites, including across module boundaries.
        std::set<std::pair<FileID, std::size_t>> constants;
        for (std::size_t i = 0; i < program.functions.size(); ++i) {
            if (checkpoint) checkpoint();
            std::vector<std::pair<DeclarationRef, ExprID>> needed;
            for (const auto& b : program.functions[i].blocks)
                for (const auto& op : b.instructions) if (op.constant && op.target && constants.emplace(op.constant->first, op.constant->second.index).second)
                    needed.emplace_back(*op.target, op.constant->second);
            for (auto [ref, id] : needed)
                program.functions.push_back(Lowerer(index, names, types, resolved.at(ref.file), ref, {}, options, program, false, checkpoint).initializer(id));
        }
        return program;
    }
} // namespace AOO::Frontend::MIR