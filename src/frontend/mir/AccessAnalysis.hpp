#pragma once

#include <deque>
#include <map>
#include <set>

#include "mir.hpp"

namespace AOO::Frontend::MIR {
    struct AccessAnalysis {
    private:
        struct Location {
            LocalID root;
            std::vector<std::string> path{};
            inline auto operator<=>(const Location&) const = default;
        };
        using Locations = std::set<Location>;
        struct Loan {
            Location place;
            bool exclusive;
            bool callee = false;
            inline auto operator<=>(const Loan&) const = default;
        };
        struct State {
            std::map<Location, Locations> origins;
            Locations exposed;
            std::map<std::size_t, std::set<Loan>> calls, loops;
            std::map<LocalID, Loan> payloads;
            std::set<LocalID> ended;
            inline bool operator==(const State&) const = default;
        };
        const Function& fn;
        const TypeTable& types;
        const Program& program;
        std::vector<Diagnostic>& diagnostics;
        std::set<std::pair<std::size_t, std::string>> reported;
        std::vector<LocalID> roots;

        inline void error(SourceRange at, const char* code, const char* message, const char* help = "") {
            if (reported.emplace(at.begin, code).second)
                diagnostics.push_back({code, message, at, {}, DiagnosticSeverity::Error, {}, help});
        }
        static inline bool overlaps(const Location& a, const Location& b) {
            if (a.root != b.root) return false;
            for (std::size_t i = 0; i < std::min(a.path.size(), b.path.size()); ++i) {
                if (a.path[i] == b.path[i] || a.path[i] == "[?]" || b.path[i] == "[?]") continue;
                return false;
            }
            // A pointer and the object it points at are separate storage.
            const auto& longer = a.path.size() > b.path.size() ? a.path : b.path;
            return std::find(longer.begin() + std::min(a.path.size(), b.path.size()), longer.end(), "*") == longer.end();
        }
        inline Location location(const Place& p) const {
            const auto& view = fn.locals[p.local].packElementView;
            Location result = view ? location(*view) : Location{roots[p.local]};
            for (const auto& step : p.path) {
                if (step.kind == ProjectionKind::Dereference) result.path.emplace_back("*");
                else if (step.kind == ProjectionKind::Element) result.path.push_back(step.constantIndex ? "[" + std::to_string(*step.constantIndex) + "]" : "[?]");
                else result.path.push_back("." + step.member);
            }
            return result;
        }
        inline Locations origins(const State& state, const Location& p) const {
            Locations found;
            for (const auto& [path, values] : state.origins)
                if (overlaps(path, p)) found.insert(values.begin(), values.end());
            return found;
        }
        inline Locations referenced(const State& state, const Place& place) const {
            auto p = location(place);
            auto deref = std::ranges::find(p.path, "*");
            if (deref == p.path.end()) return {p};
            // Pointer arithmetic and another indirection leave the statically known subobject.
            if (std::ranges::any_of(deref + 1, p.path.end(), [](const auto& step) { return step == "*" || step.starts_with("["); })) return {p};
            Location pointer{p.root, {p.path.begin(), deref}};
            auto known = origins(state, pointer);
            if (known.empty()) return {p};
            Locations result;
            for (auto base : known) {
                base.path.insert(base.path.end(), deref + 1, p.path.end());
                result.insert(std::move(base));
            }
            return result;
        }
        inline bool carriesAddress(SemanticTypeID id) const {
            const auto form = types[types.valueType(id)].form;
            return form == TypeForm::Pointer
                || form == TypeForm::Slice
                || form == TypeForm::Nullable
                || form == TypeForm::Iterator
                || form == TypeForm::Function
                || form == TypeForm::Closure
                || form == TypeForm::Nominal
                || form == TypeForm::Array;
        }
        inline void writeHeldCallee(const State& state, const Location& place, SourceRange at) {
            for (const auto& [id, loans] : state.calls) for (const auto& loan : loans)
                if (loan.callee && overlaps(place, loan.place))
                    error(at, "own.access-overlap", "Changing this place overlaps the callable held by the call.");
        }
        inline void access(State& state, const Location& p, SourceRange at, bool write, bool move = false) {
            if (state.ended.contains(p.root)) error(at, "own.ended-binding", "This payload view ended when its matched place was accessed.");
            if (move && std::ranges::any_of(state.exposed, [&](const auto& x) { return overlaps(x, p); }))
                error(at, "own.address-exposed", "Cannot void a place whose address has been taken.");
            for (const auto& [id, loans] : state.loops) for (const auto& loan : loans)
                if ((write || loan.exclusive) && overlaps(p, loan.place))
                    error(at, "own.loop-overlap", "This access overlaps the iterable held by the loop.");
            for (const auto& [id, loan] : state.payloads)
                if ((write || loan.exclusive) && overlaps(p, loan.place)) state.ended.insert(id);
            if (move) {
                for (const auto& [id, loans] : state.calls) for (const auto& loan : loans)
                    if (overlaps(p, loan.place))
                        error(at, "own.access-overlap", "Voiding this place overlaps another argument's live access.");
            }
        }
        inline void borrow(State& state, const Instruction& op) {
            const auto group = *op.region;
            if (op.operation == "release") { state.calls.erase(group); return; }
            const bool callee = op.operation == "callee" || op.operation == "callee-mut";
            const bool exclusive = op.operation == "borrow-mut" || op.operation == "loop-mut"
                || op.operation == "consume" || op.operation == "callee-mut";
            const auto p = location(op.place);
            access(state, p, op.at, exclusive);
            auto& loans = op.operation.starts_with("loop") ? state.loops[group] : state.calls[group];
            std::set<Loan> added;
            for (const auto& target : referenced(state, op.place)) {
                if (exclusive && !callee) writeHeldCallee(state, target, op.at);
                added.insert({target, exclusive, callee});
            }
            auto id = types.valueType(op.place.type);
            if (types[id].form == TypeForm::Nullable) id = types[id].parts.front();
            const auto& t = types[id];
            const bool pointer = t.form == TypeForm::Pointer || t.form == TypeForm::Slice;
            auto targets = origins(state, p);
            if (pointer && targets.empty()) {
                auto pointee = p;
                pointee.path.emplace_back("*");
                targets.insert(pointee);
            }
            const bool mutablePointee = pointer && types[t.parts.front()].form == TypeForm::Mutable;
            for (const auto& target : targets) {
                if (mutablePointee && !callee) writeHeldCallee(state, target, op.at);
                added.insert({target, mutablePointee});
            }
            for (const auto& a : added) for (const auto& b : loans)
                if ((a.exclusive || b.exclusive) && overlaps(a.place, b.place))
                    error(op.at, "own.access-overlap", "These arguments keep overlapping accesses alive.");
            if (op.operation != "consume") loans.insert(added.begin(), added.end());
        }
        inline void dead(State& state, LocalID id) {
            if (!fn.locals[id].global) {
                std::erase_if(state.origins, [&](const auto& pair) { return pair.first.root == id; });
                std::erase_if(state.exposed, [&](const auto& p) { return p.root == id; });
            }
            state.loops.erase(id);
            state.payloads.erase(id);
            state.ended.erase(id);
        }
        inline void apply(State& state, const Instruction& op) {
            const auto& p = op.place;
            const auto dst = location(p);
            if (op.region) { borrow(state, op); return; }
            if (op.kind == InstructionKind::Dead || op.kind == InstructionKind::Live) { dead(state, p.local); return; }
            if (op.kind == InstructionKind::Destroy) return;
            if (op.kind == InstructionKind::Void || op.kind == InstructionKind::Observe) {
                if (op.operation == "frame-address") {
                    const auto& base = op.inputs.front().place;
                    if (!indirect(base)) state.origins[dst].insert(location(base));
                    else {
                        auto sources = referenced(state, base);
                        sources.erase(location(base));
                        state.origins[dst].insert(sources.begin(), sources.end());
                    }
                    return;
                }
                const bool move = op.kind == InstructionKind::Void || op.operation == "consume-part";
                if (op.operation == "write-destination" || op.operation == "transfer-destination" || op.operation == "mutate" || op.operation == "self-assignment")
                    for (const auto& target : referenced(state, p)) writeHeldCallee(state, target, op.at);
                access(state, dst, op.at, move || !op.operation.empty(), move);
                if (indirect(p)) for (const auto& place : referenced(state, p)) access(state, place, op.at, move || !op.operation.empty());
                return;
            }
            Locations sources;
            const bool tracks = carriesAddress(p.type) || op.operation == "slice" || op.operation == "iterator";
            for (const auto& arg : op.inputs) {
                const auto src = location(arg.place);
                access(state, src, op.at, arg.access == Access::Move, arg.access == Access::Move);
                if (indirect(arg.place)) for (const auto& place : referenced(state, arg.place)) access(state, place, op.at, false);
                if (!tracks) continue;
                if (
                    op.operation == "&"
                    || (
                        (op.operation == "slice" || op.operation == "iterator")
                        && &arg == &op.inputs.front()
                        && types[types.valueType(arg.place.type)].form != TypeForm::Pointer
                        && types[types.valueType(arg.place.type)].form != TypeForm::Slice
                    )
                ) {
                    if (indirect(arg.place)) {
                        auto known = referenced(state, arg.place);
                        for (const auto& target : known) if (target != src) sources.insert(target);
                    } else {
                        const auto& local = fn.locals[arg.place.local];
                        if (op.operation == "&") {
                            if (local.parameter && local.name != "self")
                                error(op.at, "own.parameter-address", "Cannot use `&` to take this parameter's address.", "Use a pointer parameter.");
                            state.exposed.insert(src);
                        }
                        if (
                            !local.iterationView
                            && (
                                op.operation != "iterator"
                                || types[types.valueType(arg.place.type)].form == TypeForm::Nominal
                                || types[types.valueType(arg.place.type)].form == TypeForm::Array
                            )
                        ) sources.insert(src);
                        continue;
                    }
                }
                if (carriesAddress(arg.place.type)) for (const auto& target : referenced(state, arg.place)) {
                    auto values = origins(state, target);
                    sources.insert(values.begin(), values.end());
                }
            }
            if (op.operation == "payload-binding" && !fn.locals[p.local].owned && !op.inputs.empty()) {
                auto subject = location(op.inputs.front().place);
                subject.path.pop_back();
                state.payloads[p.local] = {subject, fn.locals[p.local].writable};
            }
            if (op.operation == "global-place" || op.operation == "parameter" || fn.locals[p.local].packElementView && op.operation == "iteration-binding") return;
            // Retain each field's origin independently so overwriting it kills precisely that origin.
            std::map<Location, Locations> projected;
            const bool copy = op.operation == "copy"
                || op.operation == "read"
                || op.operation == "move"
                || op.operation == "capture-value"
                || op.operation == "dup"
                || op.operation == "as";
            const auto copyOrigins = [&](const Place& source, const Location& target) {
                for (const auto& src : referenced(state, source)) for (const auto& [part, refs] : state.origins) {
                    if (!overlaps(part, src)) continue;
                    auto to = target;
                    if (part.path.size() > src.path.size())
                        to.path.insert(to.path.end(), part.path.begin() + src.path.size(), part.path.end());
                    projected[to].insert(refs.begin(), refs.end());
                }
            };
            if (copy && op.inputs.size() == 1 && tracks) {
                copyOrigins(op.inputs.front().place, dst);
            } else if (op.operation.starts_with("aggregate.") && tracks) {
                auto labels = std::string_view(op.operation).substr(10);
                const auto record = program.records.find(types.valueType(p.type));
                for (std::size_t i = 0; i < op.inputs.size(); ++i) {
                    const auto dot = labels.find('.');
                    auto label = labels.substr(0, dot);
                    auto to = dst;
                    if (label == "item" && record != program.records.end() && i < record->second.fields.size()) label = record->second.fields[i].name;
                    to.path.push_back(label == "item" ? "[" + std::to_string(i) + "]" : "." + std::string(label));
                    copyOrigins(op.inputs[i].place, to);
                    if (dot == labels.npos) break;
                    labels.remove_prefix(dot + 1);
                }
            }
            const auto destinations = referenced(state, p);
            for (const auto& target : destinations) {
                const auto& local = fn.locals[target.root];
                const bool knownStorage = std::ranges::find(target.path, "*") == target.path.end();
                for (const auto& source : sources) {
                    const auto& origin = fn.locals[source.root];
                    if (origin.global || (origin.parameter && !origin.owned) || origin.iterationView) continue;
                    if (knownStorage && (local.name == "$return" || local.global || origin.depth > local.depth))
                        error(op.at, "own.pointer-escape", "The destination outlives the storage referenced by this value.");
                }
                // An assignment through one known address replaces the old value. A branch-dependent
                // address may leave any individual target untouched, so retain its previous origins.
                if (destinations.size() == 1) std::erase_if(
                    state.origins,
                    [&](const auto& entry) {
                        return target.root == entry.first.root
                            && target.path.size() <= entry.first.path.size()
                            && std::equal(target.path.begin(), target.path.end(), entry.first.path.begin());
                    }
                );
                if (projected.empty()) {
                    if (!sources.empty()) state.origins[target].insert(sources.begin(), sources.end());
                } else for (const auto& [part, refs] : projected) {
                    auto to = target;
                    to.path.insert(to.path.end(), part.path.begin() + dst.path.size(), part.path.end());
                    state.origins[to].insert(refs.begin(), refs.end());
                }
            }
        }
        static inline bool merge(State& dst, const State& incoming) {
            auto before = dst;
            for (const auto& [key, values] : incoming.origins) dst.origins[key].insert(values.begin(), values.end());
            dst.exposed.insert(incoming.exposed.begin(), incoming.exposed.end());
            dst.ended.insert(incoming.ended.begin(), incoming.ended.end());
            dst.payloads.insert(incoming.payloads.begin(), incoming.payloads.end());
            for (const auto& [id, loans] : incoming.loops) dst.loops[id].insert(loans.begin(), loans.end());
            for (const auto& [id, loans] : incoming.calls) dst.calls[id].insert(loans.begin(), loans.end());
            return before != dst;
        }
    public:
        inline AccessAnalysis(const Function& fn, Program& program, const TypeTable& types) :
            fn(fn),
            types(types),
            program(program),
            diagnostics(program.diagnostics)
        {
            std::map<std::tuple<FileID, std::size_t, std::size_t>, LocalID> globals;
            for (LocalID i = 0; i < fn.locals.size(); ++i) {
                const auto& local = fn.locals[i];
                const auto& global = local.global;
                if (local.packElementView) roots.push_back(roots[local.packElementView->local]);
                else roots.push_back(global ? globals.emplace(std::tuple{global->file, global->declaration.index, global->declarator}, i).first->second : i);
            }
        }
        inline void run() {
            std::vector<std::optional<State>> inputs(fn.blocks.size());
            inputs.front().emplace();
            std::deque<BlockID> queue{0};
            while (!queue.empty()) {
                auto id = queue.front();
                queue.pop_front();
                auto state = *inputs[id];
                const auto& b = fn.blocks[id];
                for (const auto& op : b.instructions) apply(state, op);
                for (const auto& arg : b.exit->inputs) if (arg.access != Access::Address)
                    access(state, location(arg.place), b.exit->at, arg.access == Access::Move, arg.access == Access::Move);
                for (auto target : b.exit->edges) {
                    if (!inputs[target]) { inputs[target] = state; queue.push_back(target); }
                    else if (merge(*inputs[target], state)) queue.push_back(target);
                }
            }
        }
    };
} // namespace AOO::Frontend::MIR