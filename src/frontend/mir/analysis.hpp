#pragma once

#include <deque>
#include <map>
#include <set>
#include <tuple>

#include "AccessAnalysis.hpp"
#include "InitializationState.hpp"
#include "resolve/NameIndex.hpp"

namespace AOO::Frontend::MIR {
    struct InitializationAnalysis {
        using State = InitializationState;
    private:
        using Inputs = std::vector<std::optional<State>>;
        Function& fn;
        Program& program;
        const TypeTable& types;
        const std::map<SemanticTypeID, std::uint64_t>& sizes;
        std::vector<Diagnostic>& diagnostics;
        OwnershipProof independent;
        llvm::function_ref<void()> checkpoint;
        const AccessAnalysis::RejectedMoves* rejectedMoves = nullptr;
        bool diagnosing = false;
        bool prefix = false;
        std::vector<bool> panicSinks;
        std::set<std::uint64_t> boundaries;
        std::map<std::string, std::uint64_t> widths;
        inline void collect(const Place& p) {
            for (const auto& part : p.path) if (part.constantIndex) {
                boundaries.insert(*part.constantIndex);
                if (part.endIndex) boundaries.insert(*part.endIndex);
                else if (*part.constantIndex < UINT64_MAX) boundaries.insert(*part.constantIndex + 1);
            }
        }
        std::set<std::tuple<std::size_t, LocalID, std::string>> reported;
        static constexpr auto initialized = Initialization::Initialized;
        static constexpr auto conflict = Initialization::Conflict;

        inline void error(const Place& p, SourceRange at, std::string code, std::string message, std::string help = {}) {
            if (independent && !independent(at, p.local, {})) return;
            if (prefix || (!diagnosing && code != "own.merge-state") || (fn.locals[p.local].temporary && !fn.locals[p.local].global && code == "own.merge-state") || !reported.emplace(at.begin, p.local, code).second) return;
            const auto& name = fn.locals[p.local].name;
            diagnostics.push_back({
                std::move(code), (name.empty() ? "This value" : diagnosticCode(name)) + " " + std::move(message), at,
                {}, DiagnosticSeverity::Error, {}, std::move(help)
            });
        }
        inline bool access(State& state, const Place& p, SourceRange at, Access mode, bool writing = false) {
            if (!p.path.empty() && p.path.back().endIndex) {
                const auto end = *p.path.back().endIndex;
                auto part = p;
                part.path.back().endIndex.reset();
                bool valid = true;
                for (auto it = boundaries.lower_bound(*p.path.back().constantIndex); it != boundaries.end() && *it < end; ++it) {
                    part.path.back().constantIndex = *it;
                    valid &= access(state, part, at, mode, writing);
                }
                return valid;
            }
            if (const auto& view = fn.locals[p.local].packElementView) {
                auto element = *view;
                element.path.insert(element.path.end(), p.path.begin(), p.path.end());
                element.type = p.type;
                return access(state, element, at, mode, writing);
            }
            const auto source = p.local;
            Path path;
            bool dynamic = false;
            for (const auto& projection : p.path) {
                if (projection.kind == ProjectionKind::Dereference) return true;
                if (projection.kind == ProjectionKind::Element && !projection.constantIndex) { dynamic = true; break; }
                path.push_back(projection.kind == ProjectionKind::Element ? "[" + std::to_string(*projection.constantIndex) + "]" : "." + projection.member);
            }
            if (mode == Access::Address) return true;
            if (dynamic && mode == Access::Move) {
                error(p, at, "own.dynamic-element-move", "cannot lose an array element selected by a runtime index.");
                return false;
            }
            const auto current = state[source].at(path);
            bool valid = true;
            if (!writing || dynamic) {
                if ((current == conflict && mode != Access::Move)
                    || (fn.locals[p.local].temporary && !fn.locals[p.local].global && current != initialized)) return false;
                valid = current == initialized && !state[source].partial(path);
                if (current == Initialization::Voided) error(p, at, "own.use-void", "has been voided at this place.");
                else if (current != initialized && current != conflict) error(p, at, "own.use-uninitialized", "is used before initialization.");
                else if (current == initialized && !valid) error(p, at, "own.use-partial", "is partially voided at this place.");
            }
            if (!dynamic && (writing || mode == Access::Move)) {
                const auto newState = writing ? initialized : Initialization::Voided;
                if (mode == Access::Move && !p.path.empty() && p.path.back().kind == ProjectionKind::Payload) path.pop_back();
                state.set(source, path, newState);
                while (!path.empty()) {
                    path.pop_back();
                    const auto type = path.empty() ? fn.locals[p.local].type : p.path[path.size() - 1].type;
                    auto size = sizes.find(type);
                    if (size == sizes.end() || !size->second) break;
                    std::uint64_t equal = 0;
                    const auto& local = state[source];
                    for (const auto& [child, status] : local.parts())
                        if (child.size() == path.size() + 1 && LocalState::inside(child, path) && status == newState && !local.partial(child)) {
                            const auto width = widths.find(child.back());
                            equal += width == widths.end() ? 1 : width->second;
                        }
                    if (equal != size->second) break;
                    state.set(source, path, newState);
                }
            }
            return valid;
        }
        inline bool canMove(const Place& p, SourceRange at, bool allowIndirect, bool destroyingSelf = false) {
            const auto& local = fn.locals[p.local];
            if (local.invalid) return false;
            if (local.destructorRunning && p.path.empty() && !destroyingSelf) {
                error(p, at, "own.destructor-self", "Cannot hand over the whole receiver while its destructor is running.");
                return false;
            }
            const bool protectedField = protectedProjection(p, local, program.records, types);
            if (std::ranges::any_of(p.path, [](const auto& part) { return part.dispatchSlot.has_value(); }))
                error(p, at, "own.indirect-move", "cannot be moved or voided through a trait pointer.");
            else if (protectedField) error(p, at, "own.destructor-field", "cannot void this field or payload independently.");
            else if (indirect(p)) {
                if (allowIndirect) return true;
                error(p, at, "own.indirect-move", "cannot be moved implicitly through a pointer.", "Use `:=`.");
            } else if (
                local.owned
                || std::ranges::any_of(
                    local.contract,
                    [&](const auto& part) {
                        return p.path.size() >= part.path.size()
                            && std::equal(
                                part.path.begin(),
                                part.path.end(),
                                p.path.begin(),
                                [](const auto& a, const auto& b) { return a.kind == b.kind && a.member == b.member; }
                            );
                    }
                )
            ) return true;
            else error(p, at, "own.not-owned", "cannot be voided because this scope does not own it.");
            return false;
        }
        inline void use(State& state, const Operand& arg, SourceRange at) {
            at = arg.source.value_or(at);
            if (arg.checkedBorrow || (rejectedMoves && rejectedMoves->contains({at, arg.place.local}))) return;
            if ((arg.access == Access::Move || arg.access == Access::Transfer) && !canMove(arg.place, at, arg.access == Access::Transfer)) return;
            access(state, arg.place, at, arg.access);
        }
        inline void apply(State& state, const Instruction& op) {
            const bool selfAssignment = op.kind == InstructionKind::Observe && op.operation == "self-assignment";
            if (!selfAssignment) for (const auto& input : op.inputs) {
                if (op.operation == "destructure-self") access(state, input.place, op.at, input.access);
                else use(state, input, op.at);
            }
            switch (op.kind) {
                case InstructionKind::Live: state.set(op.place.local, {}, Initialization::Uninitialized); break;
                case InstructionKind::Dead: state.set(op.place.local, {}, Initialization::Dead); break;
                case InstructionKind::Void:
                    if (canMove(op.place, op.at, true, true)) access(state, op.place, op.at, Access::Move);
                    break;
                case InstructionKind::Observe: {
                    if (op.region) {
                        if (op.operation == "borrow" || op.operation == "borrow-mut") use(state, {op.place}, op.at);
                        break;
                    }
                    const auto& p = op.place;
                    if (op.operation == "consume-part") { use(state, {p, Access::Move}, op.at); break; }
                    if (op.operation == "frame-address") break;
                    const bool destination = selfAssignment || op.operation == "write-destination" || op.operation == "transfer-destination";
                    bool writable = fn.locals[p.local].writable;
                    Path path;
                    for (const auto& part : p.path) {
                        if (part.kind == ProjectionKind::Dereference)
                            writable = part.writableVoidPointee || types[part.type].form == TypeForm::Mutable;
                        path.push_back(part.kind == ProjectionKind::Element ? part.constantIndex ? "[" + std::to_string(*part.constantIndex) + "]" : "[?]" : "." + part.member);
                    }
                    const auto& local = state[p.local];
                    const bool empty = !indirect(p) && local.at(path) == Initialization::Voided && !local.partial(path);
                    const bool unknown = local.at(path) == conflict;
                    if (op.operation == "transfer-destination" && !indirect(p) && !empty && !unknown)
                        error(p, op.at, "own.transfer-live", "must be wholly voided before transferring into it.");
                    const bool immutable =
                        (op.operation == "mutate" || op.operation == "grant" || (destination && !empty && !unknown))
                        && !writable
                        && fn.locals[p.local].type.index > TypeTable::inferred.index
                        && (op.operation != "mutate" || local.at(path) == initialized);
                    if (immutable) error(p, op.at, "own.immutable", "cannot be modified through an immutable place.");
                    if (selfAssignment && diagnosing) {
                        program.selfAssignments.insert(op.at);
                        if (access(state, op.inputs.front().place, op.at, Access::Read) && !immutable)
                            diagnostics.push_back({"own.self-assignment", "Assigning a variable to itself has no effect.", op.at, {}, DiagnosticSeverity::Warning});
                    }
                    if (!destination) access(state, p, op.at, Access::Read);
                    break;
                }
                case InstructionKind::Assign:
                    // A compound assignment to a voided place already failed on its input.
                    if (
                        !op.inputs.empty()
                        && op.inputs.front().place.local == op.place.local
                        && op.place.path.empty()
                        && state[op.place.local].base != initialized
                    ) break;
                    access(state, op.place, op.at, Access::Read, true);
                    break;
                case InstructionKind::Destroy: break;
            }
        }
        inline bool merge(State& input, const State& incoming, SourceRange at, bool* orderSensitive = nullptr, bool report = true,
            const State* afterPost = nullptr) {
            bool changed = false;
            const auto previous = input;
            previous.forEachDifference(incoming, [&](LocalID id, const LocalState& old, const LocalState& next) {
                if (old.base == conflict) return;
                if (orderSensitive) {
                    // Keep the existing worklist and its diagnostic order for user bindings.
                    if (!fn.locals[id].temporary || fn.locals[id].global) *orderSensitive = true;
                } else if (report && next.base != conflict && old.base != Initialization::Dead && next.base != Initialization::Dead
                    && (!afterPost || (*afterPost)[id].base == conflict)) {
                    error({id, fn.locals[id].type}, at, "own.merge-state", "has different initialization states on incoming paths.");
                }
                input.set(id, {}, conflict);
                changed = true;
            });
            return changed;
        }

        inline State transfer(BlockID id, State state) {
            const auto& b = fn.blocks[id];
            // Exit cleanup ends runtime lifetimes, but the bindings are still
            // in lexical scope in the following diagnostic-only sequence.
            for (const auto& op : b.instructions)
                if (!prefix || op.kind != InstructionKind::Dead) apply(state, op);
            if (!b.exit) return state;
            const auto& exit = *b.exit;
            for (const auto& arg : exit.inputs) use(state, arg, exit.at);
            if (exit.result) access(state, *exit.result, exit.at, Access::Read, true);
            if (exit.iteratorReturn) access(state, *exit.iteratorReturn, exit.at, Access::Read, true);
            return state;
        }

        inline auto propagationEnd(const Exit& exit) const {
            return std::find_if(exit.edges.rbegin(), exit.edges.rend(), [&](BlockID target) {
                return !panicSinks[target];
            }).base();
        }

        inline bool solveForward(Inputs& inputs) {
            std::vector<std::size_t> predecessors(fn.blocks.size());
            for (const auto& b : fn.blocks) for (auto target : b.exit->edges) ++predecessors[target];
            std::vector<BlockID> order;
            for (BlockID id = 0; id < predecessors.size(); ++id) if (predecessors[id] == 0) order.push_back(id);
            for (std::size_t i = 0; i < order.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
                for (auto target : fn.blocks[order[i]].exit->edges) if (--predecessors[target] == 0) order.push_back(target);
            }
            if (order.size() != fn.blocks.size()) return false;

            // Once every predecessor has contributed, an acyclic block needs only one visit.
            // A long chain of value conditionals would otherwise revisit the same joins for each branch.
            for (std::size_t i = 0; i < order.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
                const auto id = order[i];
                if (!inputs[id]) continue;
                auto state = transfer(id, *inputs[id]);
                const auto& exit = *fn.blocks[id].exit;
                const auto end = propagationEnd(exit);
                for (auto edge = exit.edges.begin(); edge != end; ++edge) {
                    const auto target = *edge;
                    if (panicSinks[target]) continue;
                    if (!inputs[target]) inputs[target] = std::next(edge) == end ? std::move(state) : state;
                    else {
                        bool orderSensitive = false;
                        merge(*inputs[target], state, exit.at, &orderSensitive);
                        if (orderSensitive) return false;
                    }
                }
            }
            return true;
        }

        inline void solveWorklist(Inputs& inputs, std::optional<BlockID> stop = {}) {
            std::vector<std::vector<BlockID>> predecessors(fn.blocks.size());
            for (BlockID id = 0; id < fn.blocks.size(); ++id)
                if (fn.blocks[id].exit) for (auto target : fn.blocks[id].exit->edges)
                    if (!panicSinks[target]) predecessors[target].push_back(id);
            Inputs outputs(fn.blocks.size());
            std::deque<BlockID> queue{0};
            std::size_t visited = 0;
            while (!queue.empty()) {
                if (checkpoint && visited++ % 64 == 0) checkpoint();
                const auto id = queue.front();
                queue.pop_front();
                if (id == stop || !fn.blocks[id].exit) continue;
                outputs[id] = transfer(id, *inputs[id]);
                const auto& exit = *fn.blocks[id].exit;
                const auto end = propagationEnd(exit);
                for (auto edge = exit.edges.begin(); edge != end; ++edge) {
                    const auto target = *edge;
                    if (panicSinks[target]) continue;
                    // Re-evaluating an edge replaces its previous state. Iterations of
                    // the solver are not distinct control-flow paths.
                    std::optional<State> updated;
                    for (auto source : predecessors[target]) {
                        if (!outputs[source]) continue;
                        if (!updated) updated = *outputs[source];
                        else merge(*updated, *outputs[source], {}, nullptr, false);
                    }
                    bool changed = !inputs[target];
                    if (!changed) inputs[target]->forEachDifference(*updated, [&](auto, const auto&, const auto&) { changed = true; });
                    if (changed) {
                        inputs[target] = std::move(updated);
                        queue.push_back(target);
                    }
                }
            }
            if (!stop) for (BlockID target = 0; target < fn.blocks.size(); ++target) {
                if (checkpoint && target % 64 == 0) checkpoint();
                const auto* afterPost = fn.blocks[target].beforeLoopPost && outputs[target] ? &*outputs[target] : nullptr;
                std::optional<State> combined;
                for (auto source : predecessors[target]) {
                    if (!outputs[source]) continue;
                    if (!combined) combined = *outputs[source];
                    else merge(*combined, *outputs[source], fn.blocks[target].mergeAt.value_or(fn.blocks[source].exit->at), nullptr, true, afterPost);
                }
            }
        }
        inline bool prepare(std::optional<BlockID> stop = {}) {
            // Partition array expansions only at indices the function can distinguish.
            bool wholeLocalWrites = true;
            enum struct IncomingEdge { None, CheckFailure, Other };
            std::vector incoming(fn.blocks.size(), IncomingEdge::None);
            for (const auto& b : fn.blocks) {
                for (const auto& op : b.instructions) {
                    collect(op.place);
                    if (op.kind == InstructionKind::Assign || op.kind == InstructionKind::Void || op.operation == "consume-part")
                        wholeLocalWrites &= op.place.path.empty();
                    // A compound assignment can preserve the previous state of its destination.
                    if (op.kind == InstructionKind::Assign && !op.inputs.empty() && op.inputs.front().place.local == op.place.local)
                        wholeLocalWrites = false;
                    for (const auto& arg : op.inputs) {
                        collect(arg.place);
                        if (arg.access == Access::Move) wholeLocalWrites &= arg.place.path.empty();
                    }
                }
                if (!b.exit) continue;
                for (std::size_t i = 0; i < b.exit->edges.size(); ++i) {
                    auto& edge = incoming[b.exit->edges[i]];
                    const bool checkFailure = b.exit->kind == ExitKind::Check && b.exit->edges.size() == 2 && i == 1;
                    edge = edge == IncomingEdge::None && checkFailure ? IncomingEdge::CheckFailure : IncomingEdge::Other;
                }
                for (const auto& arg : b.exit->inputs) {
                    collect(arg.place);
                    if (arg.access == Access::Move) wholeLocalWrites &= arg.place.path.empty();
                }
                if (b.exit->iteratorReturn) collect(*b.exit->iteratorReturn);
                wholeLocalWrites &= !b.exit->result || b.exit->result->path.empty();
            }
            // A unique, empty failure sink has no uses, merges or cleanup.
            // Keep it in the CFG and visit the Check's own operands as usual.
            panicSinks.resize(fn.blocks.size());
            for (BlockID id = 1; id < fn.blocks.size(); ++id) {
                const auto& block = fn.blocks[id];
                const auto& exit = block.exit;
                panicSinks[id] = id != stop && incoming[id] == IncomingEdge::CheckFailure && block.instructions.empty()
                    && exit && exit->kind == ExitKind::Panic && exit->inputs.empty() && !exit->result && exit->edges.empty();
            }
            for (auto it = boundaries.begin(); it != boundaries.end() && std::next(it) != boundaries.end(); ++it)
                widths["[" + std::to_string(*it) + "]"] = *std::next(it) - *it;
            return wholeLocalWrites;
        }
    public:
        inline InitializationAnalysis(Function& fn, Program& program, const TypeTable& types, OwnershipProof independent = {},
            llvm::function_ref<void()> checkpoint = {}) :
            fn(fn), program(program), types(types), sizes(program.aggregateSizes), diagnostics(program.diagnostics), independent(independent),
            checkpoint(checkpoint) {}

        // The enclosing CFG may still be under construction. Follow only paths
        // leading to this exit and leave all diagnostics to the normal pass.
        inline State afterExit(BlockID at, SourceRange statement, State incoming) {
            prefix = true;
            prepare(at);
            incoming.resize(fn.locals.size());
            Inputs inputs(fn.blocks.size());
            inputs.front() = std::move(incoming);
            solveWorklist(inputs, at);
            if (inputs[at]) return transfer(at, std::move(*inputs[at]));

            // All arms may leave before an if/match join. Keep only facts that
            // agree across those exits, ignoring returns in earlier statements.
            std::optional<State> common;
            for (BlockID id = 0; id < fn.blocks.size(); ++id) {
                const auto& exit = fn.blocks[id].exit;
                if (!inputs[id] || !exit || exit->at.begin < statement.begin || exit->at.end > statement.end) continue;
                if (exit->kind == ExitKind::Panic || (!exit->edges.empty() && exit->kind != ExitKind::Jump)) continue;
                auto state = transfer(id, std::move(*inputs[id]));
                if (!common) common = std::move(state);
                else merge(*common, state, exit->at);
            }
            if (common) return std::move(*common);
            return State(fn.locals.size(), conflict);
        }

        inline void run(const State* incoming = nullptr, const AccessAnalysis::RejectedMoves* rejected = nullptr) {
            rejectedMoves = rejected;
            const bool wholeLocalWrites = prepare();
            Inputs inputs(fn.blocks.size());
            const auto initialize = [&] {
                auto& state = inputs.front().emplace(incoming ? *incoming : State{});
                state.resize(fn.locals.size());
            };
            initialize();
            if (!wholeLocalWrites || !solveForward(inputs)) {
                for (auto& input : inputs) input.reset();
                initialize();
                solveWorklist(inputs);
            }
            // Once the fixed point is known, report uses once and specialize destruction points.
            diagnosing = true;
            const auto position = [](const auto& entry) { return entry.first; };
            std::ranges::sort(fn.cleanupSites, {}, position);
            std::ranges::stable_sort(fn.cleanupEdges, {}, position);
            for (std::size_t i = 0; i < fn.blocks.size(); ++i) {
                if (panicSinks[i]) continue;
                if (!inputs[i]) {
                    // Grant and increment require a writable binding even in an unreachable block.
                    State state(fn.locals.size(), initialized);
                    for (const auto& op : fn.blocks[i].instructions)
                        if (op.kind == InstructionKind::Observe && (op.operation == "grant" || op.operation == "mutate")) apply(state, op);
                    continue;
                }
                auto state = std::move(*inputs[i]);
                auto& b = fn.blocks[i];
                if (const auto edge = std::ranges::lower_bound(fn.cleanupEdges, i, {}, position);
                    edge != fn.cleanupEdges.end() && edge->first == i)
                    fn.cleanupPaths.push_back(edge->second);
                std::size_t instruction = 0;
                auto cleanup = std::ranges::lower_bound(fn.cleanupSites, std::pair{i, instruction}, {}, position);
                for (auto& op : b.instructions) {
                    if (op.kind == InstructionKind::Destroy) {
                        const auto& local = state[op.place.local];
                        Path path;
                        bool indirect = false;
                        for (const auto& p : op.place.path) {
                            if (p.kind == ProjectionKind::Dereference || (p.kind == ProjectionKind::Element && !p.constantIndex)) { indirect = true; break; }
                            path.push_back(p.kind == ProjectionKind::Element ? "[" + std::to_string(*p.constantIndex) + "]" : "." + p.member);
                        }
                        op.destructionParts.clear();
                        op.ifLive = !indirect && fn.locals[op.place.local].temporary && local.at(path) == conflict;
                        op.destroyRoot = indirect || local.at(path) == initialized || op.ifLive;
                        if (!indirect) for (const auto& [part, status] : local.parts())
                            if (part.size() > path.size() && LocalState::inside(part, path)) {
                                Path relative(part.begin() + path.size(), part.end());
                                for (auto& step : relative) {
                                    auto width = widths.find(step);
                                    if (width != widths.end() && width->second > 1) step += "+" + std::to_string(width->second);
                                }
                                op.destructionParts.emplace_back(std::move(relative), status == initialized);
                            }
                    }
                    if (cleanup != fn.cleanupSites.end() && cleanup->first == std::pair{i, instruction}) {
                        if (op.destroyRoot || !op.destructionParts.empty())
                            fn.cleanups.push_back({cleanup->second, op.place, op.destructionParts, op.destroyRoot});
                        ++cleanup;
                    }
                    ++instruction;
                    apply(state, op);
                }
                std::erase_if(
                    b.instructions,
                    [](const Instruction& op) {
                        return op.kind == InstructionKind::Destroy && !op.destroyRoot && op.destructionParts.empty();
                    }
                );
                for (const auto& arg : b.exit->inputs) use(state, arg, b.exit->at);
            }
            fn.cleanupSites.clear();
            fn.cleanupEdges.clear();
        }
    };

    inline std::optional<Diagnostic> validate(const Function& fn, const TypeTable& types) {
        const auto valid = [&](const Place& p) {
            if (p.local >= fn.locals.size()) return false;
            auto type = fn.locals[p.local].type;
            for (const auto& projection : p.path) {
                if (projection.endIndex && (!projection.constantIndex || *projection.constantIndex >= *projection.endIndex)) return false;
                if (projection.type.index >= types.size() || (projection.index && *projection.index >= fn.locals.size())) return false;
                type = projection.type;
            }
            return type == p.type && type.index < types.size();
        };
        const auto failure = [&](SourceRange at, std::string message) -> std::optional<Diagnostic> {
            return Diagnostic{"mir.invalid", diagnosticCode(fn.name) + ": " + std::move(message), at};
        };
        if (fn.blocks.empty()) return failure({fn.source.file, 0, 0}, "missing entry block.");
        for (const auto& local : fn.locals)
            if (local.type.index >= types.size()) return failure(local.at, "invalid local type.");
        for (const auto& b : fn.blocks) {
            if (!b.exit) return failure(fn.locals.empty() ? SourceRange{fn.source.file, 0, 0} : fn.locals.front().at, "unterminated block.");
            for (const auto& op : b.instructions) {
                if (!valid(op.place)) return failure(op.at, "invalid destination.");
                for (const auto& arg : op.inputs) if (!valid(arg.place)) return failure(op.at, "invalid operand.");
                if (op.kind != InstructionKind::Assign) continue;
                if (op.operation == "copy" || op.operation == "read" || op.operation == "move" || op.operation == "capture-value"
                    || op.operation == "destructure-self") {
                    if (op.inputs.size() != 1) return failure(op.at, "assignment requires one source.");
                    const auto src = op.inputs.front().place.type;
                    if (!types.accepts(op.place.type, src, false) && types[src].name != "^")
                        return failure(op.at, "inconsistent assignment from " + diagnosticCode(types.spelling(src)) + " to " + diagnosticCode(types.spelling(op.place.type)) + ".");
                }
            }
            const auto& term = *b.exit;
            for (auto edge : term.edges) if (edge >= fn.blocks.size()) return failure(term.at, "invalid successor.");
            for (const auto& arg : term.inputs) if (!valid(arg.place)) return failure(term.at, "invalid terminator operand.");
            if (term.result && !valid(*term.result)) return failure(term.at, "invalid terminator destination.");
            if (term.iteratorReturn && (!valid(*term.iteratorReturn) || term.operation != "iterator-next" || term.edges.size() != 3))
                return failure(term.at, "invalid discarded iterator result.");
            if (term.operation == "iterator-next" || term.operation == "iterator-resume") {
                if (term.inputs.size() != 1 || types[types.valueType(term.inputs.front().place.type)].form != TypeForm::Iterator)
                    return failure(term.at, "invalid iterator operand.");
            }
            if ((term.kind == ExitKind::Branch || term.kind == ExitKind::Check) && term.edges.size() != 2) return failure(term.at, "missing branch.");
            if (term.kind == ExitKind::Jump && term.edges.size() != 1) return failure(term.at, "invalid jump.");
            if (term.kind == ExitKind::Check && (!fn.blocks[term.edges[1]].exit || fn.blocks[term.edges[1]].exit->kind != ExitKind::Panic)) return failure(term.at, "missing panic edge.");
            if (term.kind == ExitKind::Switch && term.labels.size() != term.edges.size()) return failure(term.at, "missing switch label.");
            if (term.kind == ExitKind::Return || term.kind == ExitKind::Panic || term.kind == ExitKind::Unreachable) {
                if (!term.edges.empty()) return failure(term.at, "terminal exit has successors.");
            }
            if (term.kind == ExitKind::GeneratorStart || term.kind == ExitKind::Yield) {
                std::set<LocalID> frame;
                for (auto id : term.suspendedLocals)
                    if (id >= fn.locals.size() || !frame.insert(id).second) return failure(term.at, "invalid suspended local.");
                if (!fn.generatorReturn || term.edges.size() != 2 || term.result)
                    return failure(term.at, "invalid generator control flow.");
                if (term.kind == ExitKind::GeneratorStart && (&b != &fn.blocks.front() || !term.inputs.empty()))
                    return failure(term.at, "invalid generator entry.");
                if (term.kind == ExitKind::Yield && (term.inputs.size() > 1
                    || (!term.inputs.empty() && !types.accepts(types[fn.result].parts.front(), term.inputs.front().place.type, true))))
                    return failure(term.at, "inconsistent yield type.");
            }
            if (term.kind == ExitKind::Return && !term.inputs.empty() && !types.accepts(fn.bodyResult(), term.inputs.front().place.type, true))
                return failure(term.at, "inconsistent return type.");
            if (term.kind == ExitKind::Call) {
                if (term.operation == "invoke" && (term.target || term.instance))
                    return failure(term.at, "indirect call has a declaration target or instance.");
                if (term.signature.index >= types.size() || term.edges.size() > 1) return failure(term.at, "invalid call signature or continuation.");
                const auto& sig = types[term.signature];
                if (sig.form != TypeForm::Function && sig.form != TypeForm::Closure) continue;
                const bool cCall = term.operation == "c-call" || term.operation == "c-variadic";
                if (term.operation == "dispatch" && (term.target || !term.dispatchSlot || term.inputs.empty() || !indirect(term.inputs.front().place)))
                    return failure(term.at, "invalid trait dispatch.");
                const std::size_t prefix = cCall || term.operation == "dispatch" || term.operation == "direct" || term.operation == "method" || term.operation == "operator" ? 0 : 1;
                const auto required = prefix + sig.parts.size() - 1;
                if (
                    !term.result
                    || !types.accepts(sig.parts.front(), term.result->type, true)
                    || (term.operation == "c-variadic" ? term.inputs.size() < required : term.inputs.size() != required)
                ) return failure(term.at, "inconsistent call signature.");
                if (term.operation == "invoke" && !types.accepts(term.signature, term.inputs.front().place.type, true))
                    return failure(term.at, "callee does not have the recorded signature.");
                for (std::size_t i = 1; i < sig.parts.size(); ++i) {
                    auto input = term.inputs[prefix + i - 1].place.type;
                    if (i == 1 && term.operation == "dispatch" && term.dispatchComponent) {
                        const auto& intersection = types[types.valueType(input)];
                        if (intersection.form != TypeForm::TraitCombination || *term.dispatchComponent >= intersection.parts.size())
                            return failure(term.at, "invalid trait dispatch component.");
                        input = intersection.parts[*term.dispatchComponent];
                    }
                    if (!(cCall ? types.sameCType(sig.parts[i], input) : types.accepts(sig.parts[i], input, true)))
                        return failure(term.at, "inconsistent call argument.");
                }
            }
        }
        return {};
    }
    inline void analyze(Program& program, const ProgramTypes& checked, const NameIndex& index, const Interner& names,
        llvm::function_ref<void()> checkpoint = {}) {
        const auto& types = checked.table;
        for (auto& fn : program.functions) {
            if (checkpoint) checkpoint();
            if (auto error = validate(fn, types)) program.diagnostics.push_back(std::move(*error));
            else {
                const auto first = program.diagnostics.size();
                AccessAnalysis accesses(fn, program, types);
                InitializationAnalysis(fn, program, types, {}, checkpoint).run(nullptr, &accesses.run(checkpoint));
                if (fn.instance && program.diagnostics.size() != first)
                    checked.instances[*fn.instance].annotate(program.diagnostics, first, index.files.at(fn.source.file)->ast, types, names);
            }
        }
        // A source assignment can be checked in several specializations.
        std::set<SourceRange> failedAssignments;
        for (const auto& d : program.diagnostics)
            if (d.severity == DiagnosticSeverity::Error && program.selfAssignments.contains(d.range)) failedAssignments.insert(d.range);
        std::set<std::pair<SourceRange, std::string>> reported;
        std::set<std::tuple<SourceRange, std::string, std::string, std::string>> overlaps;
        std::erase_if(program.diagnostics, [&](const Diagnostic& d) {
            if (d.code == "own.access-overlap" && !overlaps.emplace(d.range, d.code, d.message, d.context).second) return true;
            return d.code.starts_with("own.") && program.selfAssignments.contains(d.range)
                && ((d.code == "own.self-assignment" && failedAssignments.contains(d.range)) || !reported.emplace(d.range, d.code).second);
        });
    }

    inline std::vector<Diagnostic> definitionOwnership(Program& program, const GenericDefinitions& definitions,
        llvm::function_ref<void()> checkpoint = {}) {
        const auto& types = definitions.types.table;
        std::vector<Diagnostic> independent;
        std::map<SemanticTypeID, bool> dependence;
        const auto depends = [&](this const auto& inspect, SemanticTypeID type) -> bool {
            if (const auto it = dependence.find(type); it != dependence.end()) return it->second;
            const auto& shape = types[type];
            const bool answer = type.index <= TypeTable::inferred.index || shape.form == TypeForm::Parameter
                || shape.form == TypeForm::TraitSelf || shape.form == TypeForm::DependentType
                || shape.form == TypeForm::ValueParameter || shape.form == TypeForm::ValueExpression
                || shape.form == TypeForm::PackElement || shape.lengthParameter.has_value() || shape.dependentExpression
                || std::ranges::any_of(shape.parts, inspect) || std::ranges::any_of(shape.captures, inspect);
            return dependence.emplace(type, answer).first->second;
        };
        for (auto& fn : program.functions) {
            if (checkpoint) checkpoint();
            if (validate(fn, types)) continue;
            const auto& scope = definitions.ownershipScopes.at(*fn.instance);
            std::vector<std::size_t> unknown(fn.locals.size(), scope.before);
            std::vector<bool> produced(fn.locals.size());
            for (LocalID id = 0; id < fn.locals.size(); ++id)
                if (const auto use = scope.uses.find(fn.locals[id].at); use != scope.uses.end())
                    unknown[id] = std::min(unknown[id], use->second);
            const auto unstable = [&](const Place& p, SourceRange at) {
                unknown[p.local] = std::min(unknown[p.local], at.begin);
            };
            const auto read = [&](const Operand& arg, SourceRange at) {
                if (arg.dependentMove) {
                    // The read itself is required, while any invalidation is instance-specific.
                    unknown[arg.place.local] = std::min(unknown[arg.place.local], arg.source.value_or(at).end);
                    if (const auto& view = fn.locals[arg.place.local].packElementView)
                        unknown[view->local] = std::min(unknown[view->local], arg.source.value_or(at).end);
                    return;
                }
                if (arg.access == Access::Address || arg.access == Access::Transfer) return;
                const auto type = types.valueType(arg.place.type);
                const auto form = types[type].form;
                // A pointer or slice has a fixed ownership rule even when
                // its element is symbolic. A marked transfer is explicit.
                const bool unknownShape = form == TypeForm::Parameter || form == TypeForm::Deferred || form == TypeForm::DependentType
                    || form == TypeForm::TraitSelf || form == TypeForm::PackElement;
                if (form != TypeForm::Pointer && form != TypeForm::Slice && depends(type) && !arg.source
                    && (arg.access != Access::Read || unknownShape))
                    unstable(arg.place, at);
                if (const auto& view = fn.locals[arg.place.local].packElementView; view && depends(type))
                    unstable(*view, at);
            };
            for (const auto& block : fn.blocks) {
                if (block.exit->result) produced[block.exit->result->local] = true;
                if (block.exit->iteratorReturn) produced[block.exit->iteratorReturn->local] = true;
                for (const auto& arg : block.exit->inputs) read(arg, block.exit->at);
                for (const auto& op : block.instructions) {
                    if (op.kind == InstructionKind::Assign) produced[op.place.local] = true;
                    if (op.operation != "&") for (const auto& arg : op.inputs) read(arg, op.at);
                    if (op.place.type.index <= TypeTable::inferred.index) unstable(op.place, op.at);
                }
            }
            // A missing specialization can leave a slot for its result in
            // symbolic MIR without a producer. Its address proves nothing
            // about the storage an eventual call or subscript refers to.
            for (LocalID id = 0; id < fn.locals.size(); ++id)
                if (fn.locals[id].temporary && !produced[id]) unknown[id] = 0;
            const auto proof = [&](SourceRange at, LocalID root, std::optional<LocalID> peer) {
                return at.file == fn.source.file && at.end <= unknown[root] && (!peer || at.end <= unknown[*peer])
                    && std::ranges::none_of(scope.pending, [&](SourceRange range) { return range.begin < at.end && at.begin < range.end; });
            };
            for (auto& issue : fn.definitionIssues)
                if (proof(issue.diagnostic.range, issue.subject, issue.peer)) independent.push_back(std::move(issue.diagnostic));
            for (const auto& [at, subject] : fn.definitionDups)
                if (proof(at, subject, {})) program.redundantDups.try_emplace(at, true);
            const auto first = program.diagnostics.size();
            AccessAnalysis accesses(fn, program, types, proof);
            InitializationAnalysis(fn, program, types, proof, checkpoint).run(nullptr, &accesses.run(checkpoint));
            for (auto& diagnostic : program.diagnostics | std::views::drop(first))
                if (diagnostic.severity == DiagnosticSeverity::Error) independent.push_back(std::move(diagnostic));
            program.diagnostics.resize(first);
        }
        return independent;
    }
} // namespace AOO::Frontend::MIR