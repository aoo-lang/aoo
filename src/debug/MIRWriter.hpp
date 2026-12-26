#pragma once

#include "dump.hpp"
#include "mir/mir.hpp"

namespace AOO::Debug {
    struct MIRWriter {
        std::ostream& out;
        const Frontend::TypeTable& types;
        inline void place(const Frontend::MIR::Place& p) {
            out << "{\"local\":" << p.local << ",\"typeID\":" << p.type.index << ",\"type\":";
            writeJSONString(out, types.spelling(p.type));
            out << ",\"path\":[";
            for (std::size_t i = 0; i < p.path.size(); ++i) {
                if (i) out << ',';
                const auto& part = p.path[i];
                static constexpr const char* kinds[]{"field", "element", "deref", "payload"};
                out << "{\"kind\":\"" << kinds[static_cast<unsigned>(part.kind)] << "\",\"type\":";
                writeJSONString(out, types.spelling(part.type));
                if (!part.member.empty()) { out << ",\"name\":"; writeJSONString(out, part.member); }
                if (part.index) out << ",\"index\":" << *part.index;
                if (part.endIndex) out << ",\"endIndex\":" << *part.endIndex;
                if (part.constantIndex) out << ",\"constant\":" << *part.constantIndex;
                if (part.dispatchSlot) out << ",\"dispatchSlot\":" << *part.dispatchSlot;
                if (part.dispatchComponent) out << ",\"dispatchComponent\":" << *part.dispatchComponent;
                out << '}';
            }
            out << "]}";
        }
        inline void operands(const std::vector<Frontend::MIR::Operand>& args) {
            out << ",\"inputs\":[";
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (i) out << ',';
                static constexpr const char* modes[]{"read", "move", "address", "transfer"};
                out << "{\"access\":\"" << modes[static_cast<unsigned>(args[i].access)] << "\",\"place\":";
                place(args[i].place);
                out << '}';
            }
            out << ']';
        }
        inline void target(const std::optional<Frontend::DeclarationRef>& ref) {
            if (ref) out << ",\"target\":{\"file\":" << ref->file << ",\"decl\":" << ref->declaration.index << ",\"slot\":" << ref->declarator << '}';
        }
        inline void operation(std::string_view name, Frontend::SourceRange at) {
            out << ",\"begin\":" << at.begin << ",\"end\":" << at.end << ",\"op\":";
            writeJSONString(out, name);
        }
        inline void lambdaExpansion(const Frontend::ExpansionPath& path) {
            if (path.empty()) return;
            out << ",\"lambdaExpansion\":[";
            bool first = true;
            for (const auto& [offset, element] : path) {
                if (!std::exchange(first, false)) out << ',';
                out << "{\"offset\":" << offset << ",\"element\":" << element << '}';
            }
            out << ']';
        }
        inline void write(const Frontend::SourceFile& source, const Frontend::MIR::Function& fn) {
            out << "{\"file\":";
            writeJSONString(out, source.path());
            out << ",\"fileID\":" << source.id() << ",\"decl\":" << fn.source.declaration.index << ",\"function\":";
            writeJSONString(out, fn.name);
            if (fn.instance) out << ",\"instance\":" << *fn.instance;
            if (fn.initializer) out << ",\"initializer\":" << fn.initializer->index;
            if (fn.lambda) out << ",\"lambda\":" << fn.lambda->index;
            lambdaExpansion(fn.lambdaExpansion);
            if (fn.cExport) out << ",\"cExport\":true";
            out << ",\"complete\":" << (fn.complete ? "true" : "false") << ",\"result\":";
            writeJSONString(out, types.spelling(fn.result));
            if (fn.generatorReturn) { out << ",\"generatorReturn\":"; writeJSONString(out, types.spelling(*fn.generatorReturn)); }
            out << ",\"locals\":[";
            for (std::size_t i = 0; i < fn.locals.size(); ++i) {
                if (i) out << ',';
                const auto& l = fn.locals[i];
                out << "{\"name\":"; writeJSONString(out, l.name);
                out << ",\"type\":"; writeJSONString(out, types.spelling(l.type));
                out << ",\"owned\":" << (l.owned ? "true" : "false") << ",\"begin\":" << l.at.begin;
                if (l.dismantlesSelf) out << ",\"dismantlesSelf\":true";
                if (l.destructorRunning) out << ",\"destructorRunning\":true";
                out << '}';
            }
            out << "],\"blocks\":[";
            for (std::size_t i = 0; i < fn.blocks.size(); ++i) {
                if (i) out << ',';
                const auto& b = fn.blocks[i];
                out << "{\"instructions\":[";
                for (std::size_t j = 0; j < b.instructions.size(); ++j) {
                    if (j) out << ',';
                    const auto& ins = b.instructions[j];
                    static constexpr const char* kinds[]{"live", "dead", "destroy", "assign", "void", "observe"};
                    out << "{\"kind\":\"" << kinds[static_cast<unsigned>(ins.kind)] << "\",\"place\":";
                    place(ins.place);
                    if (ins.kind == Frontend::MIR::InstructionKind::Destroy) {
                        if (ins.ifLive) out << ",\"ifLive\":true";
                        out << ",\"destroyRoot\":" << (ins.destroyRoot ? "true" : "false") << ",\"parts\":[";
                        for (std::size_t k = 0; k < ins.destructionParts.size(); ++k) {
                            if (k) out << ',';
                            const auto& [path, live] = ins.destructionParts[k];
                            out << "{\"live\":" << (live ? "true" : "false") << ",\"path\":[";
                            for (std::size_t n = 0; n < path.size(); ++n) { if (n) out << ','; writeJSONString(out, path[n]); }
                            out << "]}";
                        }
                        out << ']';
                    }
                    operation(ins.operation, ins.at);
                    operands(ins.inputs);
                    target(ins.target);
                    if (ins.inlineFrame) out << ",\"inlineFrame\":true";
                    if (ins.instance) out << ",\"instance\":" << *ins.instance;
                    lambdaExpansion(ins.lambdaExpansion);
                    if (!ins.elementEquality.empty()) {
                        out << ",\"elementEquality\":[";
                        bool first = true;
                        for (const auto& [type, op] : ins.elementEquality) {
                            if (!std::exchange(first, false)) out << ',';
                            out << "{\"typeID\":" << type.index;
                            target(op.target);
                            if (op.instance) out << ",\"instance\":" << *op.instance;
                            out << '}';
                        }
                        out << ']';
                    }
                    if (ins.layoutType) { out << ",\"layoutType\":"; writeJSONString(out, types.spelling(*ins.layoutType)); }
                    if (ins.constant) out << ",\"constant\":{\"file\":" << ins.constant->first << ",\"expr\":" << ins.constant->second.index << '}';
                    out << '}';
                }
                const auto& e = *b.exit;
                static constexpr const char* kinds[]{"jump", "branch", "switch", "call", "check", "return", "panic", "unreachable", "yield", "generator-start"};
                out << "],\"exit\":{\"kind\":\"" << kinds[static_cast<unsigned>(e.kind)] << '"';
                operation(e.operation, e.at);
                operands(e.inputs);
                target(e.target);
                if (e.kind == Frontend::MIR::ExitKind::Call) { out << ",\"signature\":"; writeJSONString(out, types.spelling(e.signature)); }
                if (e.inlineFrame) out << ",\"inlineFrame\":true";
                if (e.dispatchSlot) out << ",\"dispatchSlot\":" << *e.dispatchSlot;
                if (e.dispatchComponent) out << ",\"dispatchComponent\":" << *e.dispatchComponent;
                if (e.instance) out << ",\"instance\":" << *e.instance;
                if (e.result) { out << ",\"result\":"; place(*e.result); }
                if (e.iteratorReturn) { out << ",\"iteratorReturn\":"; place(*e.iteratorReturn); }
                out << ",\"edges\":[";
                for (std::size_t j = 0; j < e.edges.size(); ++j) { if (j) out << ','; out << e.edges[j]; }
                if (e.kind == Frontend::MIR::ExitKind::GeneratorStart || e.kind == Frontend::MIR::ExitKind::Yield) {
                    out << "],\"suspendedLocals\":[";
                    for (std::size_t j = 0; j < e.suspendedLocals.size(); ++j) { if (j) out << ','; out << e.suspendedLocals[j]; }
                }
                out << "],\"labels\":[";
                for (std::size_t j = 0; j < e.labels.size(); ++j) { if (j) out << ','; writeJSONString(out, e.labels[j]); }
                out << "]}}";
            }
            out << "]}\n";
        }
    };
} // namespace AOO::Debug