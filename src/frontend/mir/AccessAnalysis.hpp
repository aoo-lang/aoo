#pragma once

#include <deque>
#include <map>
#include <set>

#include <llvm/ADT/STLFunctionalExtras.h>

#include "mir.hpp"

namespace AOO::Frontend::MIR {
    using OwnershipProof = llvm::function_ref<bool(SourceRange, LocalID, std::optional<LocalID>)>;

    struct AccessAnalysis {
        using RejectedMoves = std::set<std::pair<SourceRange, LocalID>>;

    private:
        struct Location {
            LocalID root;
            std::vector<std::string> path{};
            inline auto operator<=>(const Location&) const = default;
        };
        using Locations = std::set<Location>;
        struct Origins {
            Locations possible;
            bool uncertain = false;

            inline void include(const Origins& other) {
                possible.insert(other.possible.begin(), other.possible.end());
                uncertain |= other.uncertain;
            }
            inline bool operator==(const Origins&) const = default;
        };
        struct Loan {
            Location place;
            bool exclusive;
            bool callee = false;
            bool consuming = false;
            bool definite = true;
            inline auto operator<=>(const Loan&) const = default;
        };
        struct State {
            std::map<Location, Origins> origins;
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
        OwnershipProof independent;
        std::set<std::pair<std::size_t, std::string>> reported;
        RejectedMoves rejectedMoves;
        std::vector<LocalID> roots;
        bool reporting = false;

        inline void error(SourceRange at, LocalID subject, const char* code, const char* message, const char* help = "",
            std::optional<LocalID> peer = {}) {
            if (!reporting || (independent && !independent(at, subject, peer))) return;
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
        static inline bool overlapsKnown(const Location& a, const Location& b) {
            const auto count = std::min(a.path.size(), b.path.size());
            for (std::size_t i = 0; i < count; ++i)
                if (a.path[i] == "[?]" || b.path[i] == "[?]") return false;
            return overlaps(a, b);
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
        inline bool ownsContractPart(const Location& place) const {
            return std::ranges::any_of(fn.locals[place.root].contract, [&](const Place& field) {
                const auto owned = location(field);
                return owned.path.size() <= place.path.size() && overlaps(owned, place);
            });
        }
        inline Origins origins(const State& state, const Location& p) const {
            Origins found;
            for (const auto& [path, values] : state.origins)
                if (overlaps(path, p)) found.include(values);
            return found;
        }
        inline Locations referenced(const State& state, const Place& place, bool* definite = nullptr) const {
            auto p = location(place);
            auto deref = std::ranges::find(p.path, "*");
            if (deref == p.path.end()) return {p};
            // Pointer arithmetic and another indirection leave the statically known subobject.
            if (std::ranges::any_of(deref + 1, p.path.end(), [](const auto& step) { return step == "*" || step.starts_with("["); })) return {p};
            Location pointer{p.root, {p.path.begin(), deref}};
            auto known = origins(state, pointer);
            if (definite) *definite = !known.uncertain && known.possible.size() <= 1;
            if (known.possible.empty()) return {p};
            Locations result;
            for (auto base : known.possible) {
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
                    error(at, place.root, "own.access-overlap", "Changing this place overlaps the callable held by the call.", "", loan.place.root);
        }
        inline void access(State& state, const Location& p, SourceRange at, bool write, bool move = false) {
            if (state.ended.contains(p.root)) error(at, p.root, "own.ended-binding", "This payload view ended when its matched place was accessed.");
            if (move && std::ranges::any_of(state.exposed, [&](const auto& x) { return overlaps(x, p); }))
                error(at, p.root, "own.address-exposed", "Cannot void a place whose address has been taken.");
            for (const auto& [id, loans] : state.loops) for (const auto& loan : loans)
                if ((write || loan.exclusive) && overlaps(p, loan.place))
                    error(at, p.root, "own.loop-overlap", "This access overlaps the iterable held by the loop.", "", loan.place.root);
            for (const auto& [id, loan] : state.payloads)
                if ((write || loan.exclusive) && overlaps(p, loan.place)) state.ended.insert(id);
            for (const auto& [id, loans] : state.calls) for (const auto& loan : loans)
                if (loan.consuming && overlaps(p, loan.place))
                    error(at, p.root, "own.use-void", "An earlier argument already hands over this place.", "", loan.place.root);
            if (move) {
                for (const auto& [id, loans] : state.calls) for (const auto& loan : loans)
                    if (overlaps(p, loan.place)) {
                        if (!loan.consuming)
                            error(at, p.root, "own.access-overlap", "Voiding this place overlaps another argument's live access.", "", loan.place.root);
                        rejectedMoves.emplace(at, p.root);
                    }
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
            bool definite = true;
            for (const auto& target : referenced(state, op.place, &definite)) {
                if (exclusive && !callee) writeHeldCallee(state, target, op.at);
                added.insert({target, exclusive, callee, op.operation == "consume", definite});
            }
            for (const auto& input : op.inputs)
                for (const auto& target : referenced(state, input.place))
                    added.insert({target, true, false, true});
            auto id = types.valueType(op.place.type);
            if (types[id].form == TypeForm::Nullable) id = types[id].parts.front();
            const auto& t = types[id];
            const bool pointer = t.form == TypeForm::Pointer || t.form == TypeForm::Slice;
            const bool mutablePointee = pointer && types[t.parts.front()].form == TypeForm::Mutable;
            if (pointer) {
                // The arguments can name the same pointer place even when the
                // exact object that it points to depends on control flow.
                auto pointee = p;
                pointee.path.emplace_back("*");
                if (mutablePointee && !callee) writeHeldCallee(state, pointee, op.at);
                added.insert({std::move(pointee), mutablePointee});
            }
            const auto targets = origins(state, p);
            for (const auto& target : targets.possible) {
                if (mutablePointee && !callee) writeHeldCallee(state, target, op.at);
                added.insert({target, mutablePointee, false, false, !targets.uncertain});
            }
            for (const auto& a : added) for (const auto& b : loans)
                if ((a.exclusive || b.exclusive)
                    && (a.consuming || b.consuming ? overlaps(a.place, b.place) : overlapsKnown(a.place, b.place))) {
                    if (b.consuming) {
                        error(op.at, a.place.root, "own.use-void", "An earlier argument already hands over this place.", "", b.place.root);
                        rejectedMoves.emplace(op.at, op.place.local);
                    } else if (a.definite && b.definite)
                        error(op.at, a.place.root, "own.access-overlap", "These arguments keep overlapping accesses alive.", "", b.place.root);
                }
            loans.insert(added.begin(), added.end());
        }
        inline void dead(State& state, LocalID id) {
            if (!fn.locals[id].global) {
                std::erase_if(state.origins, [&](const auto& pair) { return pair.first.root == id; });
                std::erase_if(state.exposed, [&](const auto& p) { return p.root == id; });
            }
            state.loops.erase(id);
            state.calls.erase(id);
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
                    if (!indirect(base)) state.origins[dst].possible.insert(location(base));
                    else {
                        bool definite = true;
                        auto sources = referenced(state, base, &definite);
                        sources.erase(location(base));
                        state.origins[dst].include({std::move(sources), !definite});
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
            Origins sources;
            const bool tracks = carriesAddress(p.type) || op.operation == "slice" || op.operation == "iterator";
            for (const auto& arg : op.inputs) {
                const auto src = location(arg.place);
                access(state, src, arg.source.value_or(op.at), arg.access == Access::Move, arg.access == Access::Move);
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
                        bool definite = true;
                        auto known = referenced(state, arg.place, &definite);
                        known.erase(src);
                        sources.include({std::move(known), !definite});
                    } else {
                        const auto& local = fn.locals[arg.place.local];
                        if (op.operation == "&") {
                            if (local.parameter && !local.owned && !local.writable && local.name != "self" && !ownsContractPart(src))
                                error(op.at, src.root, "own.parameter-address", "Cannot use `&` to take this parameter's address.", "Use a pointer parameter.");
                            state.exposed.insert(src);
                        }
                        if (
                            !local.iterationView
                            && (
                                op.operation != "iterator"
                                || types[types.valueType(arg.place.type)].form == TypeForm::Nominal
                                || types[types.valueType(arg.place.type)].form == TypeForm::Array
                            )
                        ) sources.possible.insert(src);
                        continue;
                    }
                }
                if (carriesAddress(arg.place.type)) {
                    bool definite = true;
                    for (const auto& target : referenced(state, arg.place, &definite)) sources.include(origins(state, target));
                    sources.uncertain |= !definite;
                }
            }
            if (op.operation == "payload-binding" && !fn.locals[p.local].owned && !op.inputs.empty()) {
                auto subject = location(op.inputs.front().place);
                subject.path.pop_back();
                state.payloads[p.local] = {subject, fn.locals[p.local].writable};
            }
            if (op.operation == "global-place" || op.operation == "parameter" || fn.locals[p.local].packElementView && op.operation == "iteration-binding") return;
            // Retain each field's origin independently so overwriting it kills precisely that origin.
            std::map<Location, Origins> projected;
            const bool copy = op.operation == "copy"
                || op.operation == "read"
                || op.operation == "move"
                || op.operation == "capture-value"
                || op.operation == "destructure-self"
                || op.operation == "dup"
                || op.operation == "as";
            const auto copyOrigins = [&](const Place& source, const Location& target) {
                bool definite = true;
                for (const auto& src : referenced(state, source, &definite)) for (const auto& [part, refs] : state.origins) {
                    if (!overlaps(part, src)) continue;
                    auto to = target;
                    if (part.path.size() > src.path.size())
                        to.path.insert(to.path.end(), part.path.begin() + src.path.size(), part.path.end());
                    projected[to].include(refs);
                    projected[to].uncertain |= !definite;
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
            bool definite = true;
            const auto destinations = referenced(state, p, &definite);
            for (const auto& target : destinations) {
                const auto& local = fn.locals[target.root];
                const bool knownStorage = std::ranges::find(target.path, "*") == target.path.end();
                for (const auto& source : sources.possible) {
                    const auto& origin = fn.locals[source.root];
                    const bool ownedField = ownsContractPart(source);
                    if (origin.global || (origin.parameter && !origin.owned && !ownedField) || origin.iterationView) continue;
                    if (knownStorage && (local.name == "$return" || local.global || origin.depth > local.depth))
                        error(op.at, source.root, "own.pointer-escape", "The destination outlives the storage referenced by this value.", "", target.root);
                }
                // An assignment through one known address replaces the old value. A branch-dependent
                // address may leave any individual target untouched, so retain its previous origins.
                if (definite && destinations.size() == 1) std::erase_if(
                    state.origins,
                    [&](const auto& entry) {
                        return target.root == entry.first.root
                            && target.path.size() <= entry.first.path.size()
                            && std::equal(target.path.begin(), target.path.end(), entry.first.path.begin());
                    }
                );
                if (projected.empty()) {
                    if (!sources.possible.empty() || sources.uncertain || !definite) {
                        state.origins[target].include(sources);
                        state.origins[target].uncertain |= !definite;
                    }
                } else for (const auto& [part, refs] : projected) {
                    auto to = target;
                    to.path.insert(to.path.end(), part.path.begin() + dst.path.size(), part.path.end());
                    state.origins[to].include(refs);
                    state.origins[to].uncertain |= !definite;
                }
            }
        }
        static inline bool merge(State& dst, const State& incoming) {
            auto before = dst;
            for (auto& [key, origins] : dst.origins) if (!incoming.origins.contains(key)) origins.uncertain = true;
            for (const auto& [key, values] : incoming.origins) {
                auto [found, fresh] = dst.origins.try_emplace(key);
                auto& origins = found->second;
                origins.uncertain |= fresh || origins.possible != values.possible;
                origins.include(values);
            }
            dst.exposed.insert(incoming.exposed.begin(), incoming.exposed.end());
            dst.ended.insert(incoming.ended.begin(), incoming.ended.end());
            dst.payloads.insert(incoming.payloads.begin(), incoming.payloads.end());
            for (const auto& [id, loans] : incoming.loops) dst.loops[id].insert(loans.begin(), loans.end());
            for (const auto& [id, loans] : incoming.calls) dst.calls[id].insert(loans.begin(), loans.end());
            return before != dst;
        }
    public:
        inline AccessAnalysis(const Function& fn, Program& program, const TypeTable& types, OwnershipProof independent = {}) :
            fn(fn),
            types(types),
            program(program),
            diagnostics(program.diagnostics),
            independent(independent)
        {
            std::map<std::tuple<FileID, std::size_t, std::size_t>, LocalID> globals;
            for (LocalID i = 0; i < fn.locals.size(); ++i) {
                const auto& local = fn.locals[i];
                const auto& global = local.global;
                if (local.packElementView) roots.push_back(roots[local.packElementView->local]);
                else roots.push_back(global ? globals.emplace(std::tuple{global->file, global->declaration.index, global->declarator}, i).first->second : i);
            }
        }
        inline const RejectedMoves& run(llvm::function_ref<void()> checkpoint = {}) {
            std::vector<std::optional<State>> inputs(fn.blocks.size());
            inputs.front().emplace();
            std::deque<BlockID> queue{0};
            const auto visit = [&](BlockID id, State& state) {
                const auto& b = fn.blocks[id];
                for (const auto& op : b.instructions) apply(state, op);
                for (const auto& arg : b.exit->inputs) if (arg.access != Access::Address)
                    access(state, location(arg.place), arg.source.value_or(b.exit->at), arg.access == Access::Move, arg.access == Access::Move);
            };
            std::size_t visited = 0;
            while (!queue.empty()) {
                if (checkpoint && visited++ % 64 == 0) checkpoint();
                auto id = queue.front();
                queue.pop_front();
                auto state = *inputs[id];
                visit(id, state);
                for (auto target : fn.blocks[id].exit->edges) {
                    if (!inputs[target]) { inputs[target] = state; queue.push_back(target); }
                    else if (merge(*inputs[target], state)) queue.push_back(target);
                }
            }
            // A join may have arrived from only one predecessor while the
            // fixed point was being computed. Diagnose with all live origins.
            reporting = true;
            rejectedMoves.clear();
            for (BlockID id = 0; id < inputs.size(); ++id) {
                if (checkpoint && id % 64 == 0) checkpoint();
                if (inputs[id]) visit(id, *inputs[id]);
            }
            return rejectedMoves;
        }
    };
} // namespace AOO::Frontend::MIR