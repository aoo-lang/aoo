#pragma once

#include <deque>
#include <map>
#include <set>
#include <tuple>

#include "AccessAnalysis.hpp"

namespace AOO::MIR {
    enum struct Initialization { Dead, Uninitialized, Initialized, Voided, Conflict };
    using Path = std::vector<std::string>;
    struct LocalState {
        Initialization base = Initialization::Dead;
        std::map<Path, Initialization> parts{};
        inline bool operator==(const LocalState&) const = default;

        inline Initialization at(const Path& path) const {
            auto current = path;
            while (!current.empty()) {
                if (auto it = parts.find(current); it != parts.end()) return it->second;
                current.pop_back();
            }
            return base;
        }
        static inline bool inside(const Path& path, const Path& parent) {
            return path.size() >= parent.size() && std::equal(parent.begin(), parent.end(), path.begin());
        }
        inline bool partial(const Path& path) const {
            return std::ranges::any_of(parts, [&](const auto& p) { return inside(p.first, path) && p.second != at(path); });
        }
        inline void set(const Path& path, Initialization state) {
            std::erase_if(parts, [&](const auto& p) { return inside(p.first, path); });
            if (path.empty()) base = state;
            else if (at(path) != state) parts.emplace(path, state);
        }
    };
    struct InitializationAnalysis {
    private:
        using State = std::vector<LocalState>;
        Function& fn;
        const Program& program;
        const TypeTable& types;
        const std::map<SemanticTypeID, std::uint64_t>& sizes;
        std::vector<Diagnostic>& diagnostics;
        bool diagnosing = false;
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

        inline void error(const Place& p, SourceRange at, std::string code, std::string message) {
            if ((!diagnosing && code != "own.merge-state") || (fn.locals[p.local].temporary && !fn.locals[p.local].global && code == "own.merge-state") || !reported.emplace(at.begin, p.local, code).second) return;
            diagnostics.push_back({std::move(code), "'" + fn.locals[p.local].name + "' " + std::move(message), at});
        }
        inline void access(State& state, const Place& p, SourceRange at, Access mode, bool writing = false) {
            if (!p.path.empty() && p.path.back().endIndex) {
                const auto end = *p.path.back().endIndex;
                auto part = p;
                part.path.back().endIndex.reset();
                for (auto it = boundaries.lower_bound(*p.path.back().constantIndex); it != boundaries.end() && *it < end; ++it) {
                    part.path.back().constantIndex = *it;
                    access(state, part, at, mode, writing);
                }
                return;
            }
            auto& local = state[p.local];
            Path path;
            bool dynamic = false;
            for (const auto& projection : p.path) {
                if (projection.kind == ProjectionKind::Dereference) return;
                if (projection.kind == ProjectionKind::Element && !projection.constantIndex) { dynamic = true; break; }
                path.push_back(projection.kind == ProjectionKind::Element ? "[" + std::to_string(*projection.constantIndex) + "]" : "." + projection.member);
            }
            if (mode == Access::Address) return;
            if (dynamic && mode == Access::Move) {
                error(p, at, "own.dynamic-element-move", "cannot lose an array element selected by a runtime index.");
                return;
            }
            const auto current = local.at(path);
            if (!writing || dynamic) {
                if (current == conflict || (fn.locals[p.local].temporary && !fn.locals[p.local].global && current != initialized)) return;
                if (current == Initialization::Voided) error(p, at, "own.use-void", "has been voided at this place.");
                else if (current != initialized) error(p, at, "own.use-uninitialized", "is used before initialization.");
                else if (local.partial(path)) error(p, at, "own.use-partial", "is partially voided at this place.");
            }
            if (!dynamic && (writing || mode == Access::Move)) {
                const auto newState = writing ? initialized : Initialization::Voided;
                if (mode == Access::Move && !p.path.empty() && p.path.back().kind == ProjectionKind::Payload) path.pop_back();
                local.set(path, newState);
                while (!path.empty()) {
                    path.pop_back();
                    const auto type = path.empty() ? fn.locals[p.local].type : p.path[path.size() - 1].type;
                    auto size = sizes.find(type);
                    if (size == sizes.end() || !size->second) break;
                    std::uint64_t equal = 0;
                    for (const auto& [child, status] : local.parts)
                        if (child.size() == path.size() + 1 && LocalState::inside(child, path) && status == newState && !local.partial(child)) {
                            const auto width = widths.find(child.back());
                            equal += width == widths.end() ? 1 : width->second;
                        }
                    if (equal != size->second) break;
                    local.set(path, newState);
                }
            }
        }
        inline bool canMove(const Place& p, SourceRange at, bool allowIndirect) {
            const auto& local = fn.locals[p.local];
            auto id = local.type;
            bool protectedField = false;
            for (std::size_t i = 0; i < p.path.size(); ++i) {
                const auto& step = p.path[i];
                if (step.kind == ProjectionKind::Dereference) protectedField = false;
                if (step.kind == ProjectionKind::Field || step.kind == ProjectionKind::Payload) {
                    auto r = program.records.find(types.valueType(id));
                    if (
                        r != program.records.end()
                        && (
                            (r->second.destructor && !(fn.destructorSelf == p.local && i == 0))
                            || (step.kind == ProjectionKind::Payload && r->second.tag && types[*r->second.tag].name == "void")
                        )
                    ) protectedField = true;
                }
                id = step.type;
            }
            if (protectedField) error(p, at, "own.destructor-field", "cannot void this field or payload independently.");
            else if (indirect(p)) {
                if (allowIndirect) return true;
                error(p, at, "own.indirect-move", "cannot be moved implicitly through a pointer. Use ':='.");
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
            if ((arg.access == Access::Move || arg.access == Access::Transfer) && !canMove(arg.place, at, arg.access == Access::Transfer)) return;
            access(state, arg.place, at, arg.access);
        }
        inline void apply(State& state, const Instruction& op) {
            for (const auto& input : op.inputs) use(state, input, op.at);
            switch (op.kind) {
                case InstructionKind::Live: state[op.place.local].set({}, Initialization::Uninitialized); break;
                case InstructionKind::Dead: state[op.place.local] = {}; break;
                case InstructionKind::Void:
                    if (std::ranges::any_of(op.place.path, [](const auto& part) { return part.dispatchSlot.has_value(); }))
                        error(op.place, op.at, "own.indirect-move", "cannot be voided through a trait pointer.");
                    else if (canMove(op.place, op.at, true)) access(state, op.place, op.at, Access::Move);
                    break;
                case InstructionKind::Observe: {
                    if (op.region) break;
                    const auto& p = op.place;
                    if (op.operation == "consume-part") { use(state, {p, Access::Move}, op.at); break; }
                    if (op.operation == "frame-address") break;
                    const bool destination = op.operation == "write-destination" || op.operation == "transfer-destination";
                    bool writable = fn.locals[p.local].writable;
                    Path path;
                    for (const auto& part : p.path) {
                        if (part.kind == ProjectionKind::Dereference) writable = types[part.type].form == TypeForm::Mutable;
                        path.push_back(part.kind == ProjectionKind::Element ? part.constantIndex ? "[" + std::to_string(*part.constantIndex) + "]" : "[?]" : "." + part.member);
                    }
                    const auto& local = state[p.local];
                    const bool empty = !indirect(p) && local.at(path) == Initialization::Voided && !local.partial(path);
                    if (op.operation == "transfer-destination" && !indirect(p) && !empty)
                        error(p, op.at, "own.transfer-live", "must be wholly voided before transferring into it.");
                    if (
                        (op.operation == "mutate" || op.operation == "grant" || (destination && !empty))
                        && !writable
                        && fn.locals[p.local].type.index > TypeTable::inferred.index
                        && (op.operation != "mutate" || local.at(path) == initialized)
                    )
                        error(p, op.at, "own.immutable", "cannot be modified through an immutable place.");
                    if (!destination) access(state, p, op.at, Access::Read);
                    break;
                }
                case InstructionKind::Assign:
                    // A compound assignment to a voided place already failed on its input.
                    if (
                        !op.inputs.empty()
                        && op.inputs.front().place.local == op.place.local
                        && op.place.path.empty()
                        && state[op.place.local].base == Initialization::Voided
                    ) break;
                    access(state, op.place, op.at, Access::Read, true);
                    break;
                case InstructionKind::Destroy: break;
            }
        }
        inline bool merge(State& input, const State& incoming, SourceRange at) {
            bool changed = false;
            for (LocalID id = 0; id < input.size(); ++id) {
                auto& old = input[id];
                if (old == incoming[id] || old.base == conflict) continue;
                if (old.base != Initialization::Dead && incoming[id].base != Initialization::Dead)
                    error({id, fn.locals[id].type}, at, "own.merge-state", "has different initialization states on incoming paths.");
                old.set({}, conflict);
                changed = true;
            }
            return changed;
        }
    public:
        inline InitializationAnalysis(Function& fn, Program& program, const TypeTable& types) : fn(fn), program(program), types(types), sizes(program.aggregateSizes), diagnostics(program.diagnostics) {}
        inline void run() {
            // Partition array expansions only at indices the function can distinguish.
            for (const auto& b : fn.blocks) {
                for (const auto& op : b.instructions) {
                    collect(op.place);
                    for (const auto& arg : op.inputs) collect(arg.place);
                }
                for (const auto& arg : b.exit->inputs) collect(arg.place);
            }
            for (auto it = boundaries.begin(); it != boundaries.end() && std::next(it) != boundaries.end(); ++it)
                widths["[" + std::to_string(*it) + "]"] = *std::next(it) - *it;
            std::vector<std::optional<State>> inputs(fn.blocks.size());
            inputs.front().emplace(fn.locals.size());
            std::deque<BlockID> queue{0};
            while (!queue.empty()) {
                auto id = queue.front();
                queue.pop_front();
                auto state = *inputs[id];
                const auto& b = fn.blocks[id];
                for (const auto& op : b.instructions) apply(state, op);
                const auto& exit = *b.exit;
                for (const auto& input : exit.inputs) use(state, input, exit.at);
                if (exit.result) access(state, *exit.result, exit.at, Access::Read, true);
                for (auto target : exit.edges) {
                    if (!inputs[target]) { inputs[target] = state; queue.push_back(target); }
                    else if (merge(*inputs[target], state, exit.at)) queue.push_back(target);
                }
            }
            // Once the fixed point is known, report uses once and specialize destruction points.
            diagnosing = true;
            for (std::size_t i = 0; i < fn.blocks.size(); ++i) {
                if (!inputs[i]) {
                    // Grant and increment require a writable binding even in an unreachable block.
                    State state(fn.locals.size(), LocalState{initialized});
                    for (const auto& op : fn.blocks[i].instructions)
                        if (op.kind == InstructionKind::Observe && (op.operation == "grant" || op.operation == "mutate")) apply(state, op);
                    continue;
                }
                auto state = *inputs[i];
                auto& b = fn.blocks[i];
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
                        if (!indirect) for (const auto& [part, status] : local.parts)
                            if (part.size() > path.size() && LocalState::inside(part, path)) {
                                Path relative(part.begin() + path.size(), part.end());
                                for (auto& step : relative) {
                                    auto width = widths.find(step);
                                    if (width != widths.end() && width->second > 1) step += "+" + std::to_string(width->second);
                                }
                                op.destructionParts.emplace_back(std::move(relative), status == initialized);
                            }
                    }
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
        }
    };

    inline std::optional<Diagnostic> validate(const Function& fn, const TypeTable& types) {
        const auto valid = [&](const Place& p) {
            if (p.local >= fn.locals.size()) return false;
            auto type = fn.locals[p.local].type;
            for (const auto& projection : p.path) {
                if (projection.endIndex && (!projection.constantIndex || *projection.constantIndex >= *projection.endIndex)) return false;
                if (projection.type.index >= types.entries.size() || (projection.index && *projection.index >= fn.locals.size())) return false;
                type = projection.type;
            }
            return type == p.type && type.index < types.entries.size();
        };
        const auto failure = [&](SourceRange at, std::string message) -> std::optional<Diagnostic> {
            return Diagnostic{"mir.invalid", fn.name + ": " + std::move(message), at};
        };
        if (fn.blocks.empty()) return failure({fn.source.file, 0, 0}, "missing entry block.");
        for (const auto& local : fn.locals)
            if (local.type.index >= types.entries.size()) return failure(local.at, "invalid local type.");
        for (const auto& b : fn.blocks) {
            if (!b.exit) return failure(fn.locals.empty() ? SourceRange{fn.source.file, 0, 0} : fn.locals.front().at, "unterminated block.");
            for (const auto& op : b.instructions) {
                if (!valid(op.place)) return failure(op.at, "invalid destination.");
                for (const auto& arg : op.inputs) if (!valid(arg.place)) return failure(op.at, "invalid operand.");
                if (op.kind != InstructionKind::Assign) continue;
                if (op.operation == "copy" || op.operation == "read" || op.operation == "move" || op.operation == "capture-value") {
                    if (op.inputs.size() != 1) return failure(op.at, "assignment requires one source.");
                    const auto src = op.inputs.front().place.type;
                    if (!types.accepts(op.place.type, src, false) && types[src].name != "^")
                        return failure(op.at, "inconsistent assignment from " + types.spelling(src) + " to " + types.spelling(op.place.type) + ".");
                }
            }
            const auto& term = *b.exit;
            for (auto edge : term.edges) if (edge >= fn.blocks.size()) return failure(term.at, "invalid successor.");
            for (const auto& arg : term.inputs) if (!valid(arg.place)) return failure(term.at, "invalid terminator operand.");
            if (term.result && !valid(*term.result)) return failure(term.at, "invalid terminator destination.");
            if ((term.kind == ExitKind::Branch || term.kind == ExitKind::Check) && term.edges.size() != 2) return failure(term.at, "missing branch.");
            if (term.kind == ExitKind::Jump && term.edges.size() != 1) return failure(term.at, "invalid jump.");
            if (term.kind == ExitKind::Check && (!fn.blocks[term.edges[1]].exit || fn.blocks[term.edges[1]].exit->kind != ExitKind::Panic)) return failure(term.at, "missing panic edge.");
            if (term.kind == ExitKind::Switch && term.labels.size() != term.edges.size()) return failure(term.at, "missing switch label.");
            if (term.kind == ExitKind::Return || term.kind == ExitKind::Panic || term.kind == ExitKind::Unreachable) {
                if (!term.edges.empty()) return failure(term.at, "terminal exit has successors.");
            }
            if (term.kind == ExitKind::Return && !term.inputs.empty() && !types.accepts(fn.result, term.inputs.front().place.type, true))
                return failure(term.at, "inconsistent return type.");
            if (term.kind == ExitKind::Call) {
                if (term.operation == "invoke" && term.target) return failure(term.at, "indirect call has a declaration target.");
                if (term.signature.index >= types.entries.size() || term.edges.size() > 1) return failure(term.at, "invalid call signature or continuation.");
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
                for (std::size_t i = 1; i < sig.parts.size(); ++i)
                    if (
                        !(cCall ?
                            types.sameCType(sig.parts[i], term.inputs[prefix + i - 1].place.type)
                            : types.accepts(sig.parts[i], term.inputs[prefix + i - 1].place.type, true))
                    )
                        return failure(term.at, "inconsistent call argument.");
            }
        }
        return {};
    }
    inline void analyze(Program& program, const TypeTable& types) {
        for (auto& fn : program.functions) {
            if (auto error = validate(fn, types)) program.diagnostics.push_back(std::move(*error));
            else {
                AccessAnalysis(fn, program, types).run();
                InitializationAnalysis(fn, program, types).run();
            }
        }
    }
} // namespace AOO::MIR