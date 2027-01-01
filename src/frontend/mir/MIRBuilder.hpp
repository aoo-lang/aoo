#pragma once

#include <span>

#include <algorithm>
#include <map>
#include <ranges>
#include <utility>

#include "mir.hpp"
#include "resolve/NameIndex.hpp"

namespace AOO::Frontend::MIR {
    struct MIRBuilder {
    protected:
        const NameIndex& index;
        const Interner& names;
        const ProgramTypes& types;
        Program& program;
        const std::map<SemanticTypeID, Record>& records;
        std::vector<Diagnostic>& diagnostics;
        const AST& ast;
        const FileNames& resolved;
        const FunctionInstance* instance;
        const std::vector<TypedBinding>& bindings;
        Function fn;
        bool checkedArithmetic;
        bool recordImplicitCopies;
        bool recordCleanupSites;
        bool definition;
        llvm::function_ref<void()> checkpoint;

        BlockID current = 0;

        std::map<std::size_t, LocalID> locals;
        std::map<std::pair<std::size_t, std::size_t>, LocalID> packLocals;
        ExpansionPath expansionPath;

        struct InExpansion {
            ExpansionPath& path;
            ExpansionPath saved;
            InExpansion(ExpansionPath& path, ExpansionPath next) : path(path), saved(std::exchange(path, std::move(next))) {}
            ~InExpansion() { path = std::move(saved); }
        };

        inline const TypedExpansion* currentExpansion() const {
            if (!instance && !expansionPath.empty()) {
                const auto found = types.fileExpansions.find({ast.file, expansionPath});
                if (found != types.fileExpansions.end()) return &found->second;
            }
            if (instance && !expansionPath.empty()) {
                const auto found = instance->expansions.find(expansionPath);
                if (found != instance->expansions.end()) return &found->second;
            }
            return nullptr;
        }

        std::vector<std::vector<LocalID>> scopes{{}};

        std::optional<std::size_t> expressionScope{};

        struct CapturedIndex {
            LocalID binding;
            std::size_t revision;
        };
        struct CapturedStorage {
            Place source;
            std::size_t writes;
        };
        struct ArgumentPath {
            Place place;
            std::vector<std::pair<std::size_t, std::size_t>> indirectReads;
        };
        struct HeldArgument {
            Place place;
            SourceRange at;
            bool exclusive;
        };
        std::map<LocalID, std::size_t> revisions;
        std::map<LocalID, CapturedIndex> capturedIndices;
        std::map<LocalID, CapturedStorage> capturedStorage;
        std::vector<Place> storageWrites;
        std::map<std::size_t, std::vector<HeldArgument>> heldArguments;

        inline const TypedExpression& info(ExprID id) const {
            if (const auto* expanded = currentExpansion()) {
                const auto found = expanded->expressions.find(id.index);
                if (found != expanded->expressions.end()) return found->second;
            }
            if (instance) {
                const auto found = instance->expressions.find(id.index);
                if (found != instance->expressions.end()) return found->second;
                static const TypedExpression missing{};
                return missing;
            }
            return types.files.at(ast.file).expressions[id.index];
        }

        inline const TypedBinding* binding(SourceRange at) const {
            if (const auto* expanded = currentExpansion()) {
                const auto it = std::ranges::find_if(expanded->declarations, [&](const auto& b) { return b.site.begin == at.begin; });
                if (it != expanded->declarations.end()) return &*it;
            }
            const auto it = std::ranges::find_if(bindings, [&](const auto& b) { return b.site.begin == at.begin; });
            return it == bindings.end() ? nullptr : &*it;
        }

        inline std::optional<Place> bound(ExprID id, std::optional<std::size_t> packElement = {}) const {
            for (auto i : resolved.expressions[id.index]) {
                const auto& target = resolved.uses[i].target;
                if (target.binding && target.binding->file == ast.file) {
                    if (packElement) {
                        const auto packed = packLocals.find({target.binding->begin, *packElement});
                        if (packed != packLocals.end()) return root(packed->second);
                    }
                    auto found = locals.find(target.binding->begin);
                    if (found != locals.end()) return root(found->second);
                }
            }
            return {};
        }

        inline SemanticTypeID primitive(std::string name) const {
            return types.table.find({TypeForm::Primitive, std::move(name)}).value();
        }

        inline DupMode duplication(SemanticTypeID type) const {
            auto it = types.duplication.find(types.table.valueType(type));
            return it != types.duplication.end() ? it->second : DupMode::Explicit;
        }

        inline bool implicitDup(SemanticTypeID type) const { return duplication(type) == DupMode::Implicit; }

        inline bool marker(ExprID id, std::string_view op) const {
            const auto& s = ast.exprs[id.index].syntax;
            if (const auto* g = std::get_if<GroupExpr>(&s)) return marker(g->expression, op);
            if (const auto* p = std::get_if<PostfixExpr>(&s)) return op == "!" && names.text(p->operation) == op;
            if (const auto* p = std::get_if<PrefixExpr>(&s)) return op == "~" && names.text(p->operation) == op;
            return false;
        }

        inline void error(SourceRange at, std::string code, std::string message, std::string help = {}) {
            diagnostics.push_back({std::move(code), std::move(message), at, {}, DiagnosticSeverity::Error, {}, std::move(help)});
        }

        inline void ownershipError(SourceRange at, std::string code, std::string message, LocalID subject,
            std::optional<LocalID> peer = {}, std::string help = {}) {
            if (definition) fn.definitionIssues.push_back({{std::move(code), std::move(message), at, {}, DiagnosticSeverity::Error, {}, std::move(help)}, subject, peer});
            else error(at, std::move(code), std::move(message), std::move(help));
        }

        inline BlockID block() { fn.blocks.emplace_back(); return fn.blocks.size() - 1; }

        inline bool open() const { return !fn.blocks[current].exit; }

        inline void end(Exit exit) { if (open()) fn.blocks[current].exit = std::move(exit); }

        inline void jump(BlockID to, SourceRange at) { end({ExitKind::Jump, at, {to}}); }

        inline void emit(Instruction op) {
            if (!open()) return;
            if (op.kind == InstructionKind::Observe && (op.operation == "grant" || op.operation == "mutate"
                || op.operation == "write-destination" || op.operation == "transfer-destination")) {
                ++revisions[op.place.local];
                storageWrites.push_back(argumentPath(op.place).place);
            }
            fn.blocks[current].instructions.push_back(std::move(op));
        }

        inline Place root(LocalID id) const { return {id, fn.locals[id].type}; }

        inline Place project(Place base, Projection projection) {
            base.type = projection.type;
            base.path.push_back(std::move(projection));
            return base;
        }

        inline Place local(SemanticTypeID type, std::string name, SourceRange at, bool owned, bool temp, std::size_t scope) {
            const auto id = fn.locals.size();
            // A declared binding can own a value of generic type `void`, but a
            // temporary `void` result only represents the absence of a value.
            fn.locals.push_back({type, std::move(name), at, owned && (!temp || types.table[type].name != "void"), temp});
            fn.locals.back().depth = scope;
            fn.locals.back().writable = temp || types.table[type].form == TypeForm::Mutable;
            if (scope < scopes.size()) scopes[scope].push_back(id);
            const auto p = root(id);
            emit({InstructionKind::Live, p, at});
            return p;
        }

        inline Place temp(SemanticTypeID type, SourceRange at) { return local(type, {}, at, true, true, expressionScope.value_or(scopes.size() - 1)); }

        inline Place declare(const SpelledName& name, std::size_t scope, bool owned) {
            const auto* b = binding(name.at.source);
            auto p = local(b ? b->type : TypeTable::deferred, std::string(names.text(name.symbol)), name.at.source, owned, false, scope);
            if (b) fn.locals[p.local].writable = b->writable;
            locals[name.at.source.begin] = p.local;
            return p;
        }

        inline void cleanupLocals(const std::vector<LocalID>& scope, SourceRange at, std::optional<CleanupSite> site = {}) {
            const auto destroy = [&](Place place) {
                const auto& local = fn.locals[place.local];
                if (recordCleanupSites && site && open() && !local.temporary && !local.name.empty())
                    fn.cleanupSites.emplace_back(std::pair{current, fn.blocks[current].instructions.size()}, *site);
                emit({InstructionKind::Destroy, std::move(place), at, "remaining"});
            };
            for (auto id : std::views::reverse(scope)) {
                if (fn.locals[id].owned) destroy(root(id));
                for (const auto& p : std::views::reverse(fn.locals[id].contract)) destroy(p);
                emit({InstructionKind::Dead, root(id), at});
            }
        }

        inline void cleanup(std::size_t depth, SourceRange at, std::optional<CleanupSite> site = {}) {
            for (auto i = scopes.size(); i > depth; --i) cleanupLocals(scopes[i - 1], at, site);
        }

        inline void pop(SourceRange at, std::optional<CleanupSite> site = {}) {
            cleanup(scopes.size() - 1, at, site);
            scopes.pop_back();
        }

        inline void suspend(Exit exit) {
            for (const auto& scope : scopes)
                exit.suspendedLocals.insert(exit.suspendedLocals.end(), scope.begin(), scope.end());
            end(std::move(exit));
        }

        inline Operand take(const Place& p) const {
            const auto mode = duplication(p.type);
            if (definition && mode == DupMode::Dependent) return {p, Access::Read, {}, false, true};
            return {p, p.type.index > TypeTable::inferred.index && mode != DupMode::Implicit ? Access::Move : Access::Read};
        }

        inline std::vector<Place> contract(const FunctionDecl* f, std::size_t slot, Place base, bool declaration = false) {
            std::vector<Place> parts;
            if (!f || !f->contracts || slot >= f->parameters.items.size()) return parts;
            const auto& parameter = f->parameters.items[slot];
            if (parameter.transfer || !parameter.name) return parts;
            std::map<std::vector<std::size_t>, Place> ordered;
            bool valid = true;
            for (const auto& c : f->contracts->items) {
                if (c.path.size() < 2 || c.path.front().symbol != parameter.name->symbol) continue;
                auto p = base;
                std::vector<std::size_t> order;
                bool protectedField = false;
                for (std::size_t i = 1; i < c.path.size(); ++i) {
                    const auto step = std::string(names.text(c.path[i].symbol));
                    const auto parent = types.table.valueType(p.type);
                    auto it = records.find(parent);
                    SemanticTypeID field{};
                    if (it != records.end()) {
                        auto found = std::ranges::find(it->second.fields, step, &Field::name);
                        if (found != it->second.fields.end()) field = found->type;
                        else {
                            if (declaration) ownershipError(c.path[i].at.source, "own.contract-field", "A partial void contract must name a field.", base.local);
                            valid = false;
                        }
                        order.push_back(found - it->second.fields.begin());
                        protectedField |= it->second.destructor.has_value();
                        if (
                            declaration
                            && types.table[parent].declaration
                            && !index.members.at(*types.table[parent].declaration).fieldVisible(c.path[i].symbol, c.at.source, names)
                        )
                            ownershipError(c.at.source, "own.contract-visibility", "This field is private at the contract declaration.", base.local);
                    } else order.push_back(c.path[i].symbol.index);
                    p = project(p, {ProjectionKind::Field, field, step});
                }
                if (protectedField) {
                    if (declaration) ownershipError(c.at.source, "own.destructor-field", "Fields of a type with a destructor cannot be included in a void contract.", base.local);
                    valid = false;
                }
                if (std::ranges::any_of(
                        ordered,
                        [&](const auto& pair) {
                            auto n = std::min(order.size(), pair.first.size());
                            return std::equal(order.begin(), order.begin() + n, pair.first.begin());
                        }
                    )
                ) {
                    if (declaration) ownershipError(c.at.source, "own.contract-overlap", "The contract already includes this field.", base.local);
                    valid = false;
                }
                ordered.emplace(std::move(order), std::move(p));
            }
            if (!valid) return parts;
            for (auto& [order, part] : ordered) parts.push_back(std::move(part));
            return parts;
        }

        inline ArgumentPath argumentPath(const Place& place) const {
            const auto saved = capturedStorage.find(place.local);
            if (saved == capturedStorage.end() || place.path.empty() || place.path.front().kind != ProjectionKind::Dereference)
                return {place, {}};
            auto path = argumentPath(saved->second.source);
            path.indirectReads.emplace_back(path.place.path.size(), saved->second.writes);
            path.place.path.insert(path.place.path.end(), place.path.begin(), place.path.end());
            return path;
        }

        inline bool sameStorageRoot(LocalID a, LocalID b) const {
            return a == b || (fn.locals[a].global && fn.locals[a].global == fn.locals[b].global);
        }

        static inline bool differentPart(const Projection& a, const Projection& b) {
            return a.kind != b.kind || a.member != b.member
                || (a.kind == ProjectionKind::Element && a.constantIndex && b.constantIndex && a.constantIndex != b.constantIndex);
        }

        inline bool sameIndirectReads(const ArgumentPath& a, const ArgumentPath& b, std::size_t count) const {
            const auto& left = a.indirectReads;
            const auto& right = b.indirectReads;
            for (std::size_t n = 0; n < left.size() && left[n].first < count; ++n) {
                if (n >= right.size() || left[n].first != right[n].first) return false;
                const auto [prefix, first] = left[n];
                const auto last = right[n].second;
                for (std::size_t i = std::min(first, last); i < std::max(first, last); ++i) {
                    const auto& write = storageWrites[i];
                    if (sameStorageRoot(write.local, a.place.local) && write.path.size() <= prefix
                        && std::ranges::equal(write.path, std::span(a.place.path).first(write.path.size()),
                            [](const auto& x, const auto& y) { return !differentPart(x, y); }))
                        return false;
                }
            }
            return true;
        }

        inline bool sameIndex(LocalID left, LocalID right) const {
            if (left == right) return true;
            const auto a = capturedIndices.find(left), b = capturedIndices.find(right);
            if (a == capturedIndices.end() || b == capturedIndices.end() || a->second.binding != b->second.binding
                || a->second.revision != b->second.revision) return false;
            const auto latest = revisions.find(a->second.binding);
            return latest == revisions.end() || latest->second == a->second.revision;
        }

        inline void checkArgumentPaths(const HeldArgument& left, const HeldArgument& right) {
            if (!left.exclusive && !right.exclusive) return;
            const auto a = argumentPath(left.place), b = argumentPath(right.place);
            if (!sameStorageRoot(a.place.local, b.place.local)) return;

            bool indexed = false;
            std::vector<Operand> pairs;
            const auto count = std::min(a.place.path.size(), b.place.path.size());
            const auto& longer = a.place.path.size() > b.place.path.size() ? a.place.path : b.place.path;
            if (std::ranges::any_of(std::span(longer).subspan(count), [](const auto& step) {
                return step.kind == ProjectionKind::Dereference;
            })) return;
            if (!sameIndirectReads(a, b, count)) return;
            for (std::size_t i = 0; i < count; ++i) {
                const auto& x = a.place.path[i];
                const auto& y = b.place.path[i];
                if (differentPart(x, y)) return;
                if (x.kind != ProjectionKind::Element) continue;
                indexed = true;
                if (x.constantIndex && y.constantIndex) {
                    if (x.constantIndex != y.constantIndex) return;
                } else if (x.index && y.index && !sameIndex(*x.index, *y.index)) {
                    pairs.push_back({root(*x.index)});
                    pairs.push_back({root(*y.index)});
                }
            }
            if (!indexed && a.indirectReads.empty()) return;
            if (pairs.empty()) ownershipError(right.at, "own.access-overlap", "These arguments keep overlapping accesses alive.", a.place.local, b.place.local);
            else check("argument-overlap", right.at, std::move(pairs));
        }

        inline void hold(const Place& p, std::size_t region, std::string mode, SourceRange at) {
            if (mode == "release") {
                if (const auto found = heldArguments.find(region); found != heldArguments.end()) {
                    const auto& args = found->second;
                    for (std::size_t right = 1; right < args.size(); ++right)
                        for (std::size_t left = 0; left < right; ++left) checkArgumentPaths(args[left], args[right]);
                    heldArguments.erase(found);
                }
            } else if (mode == "borrow" || mode == "borrow-mut" || mode == "callee" || mode == "callee-mut") {
                heldArguments[region].push_back({p, at, mode == "borrow-mut" || mode == "callee-mut"});
            }
            Instruction op{InstructionKind::Observe, p, at, std::move(mode)};
            op.region = region;
            emit(std::move(op));
        }

        inline void holdContract(const Place& p, std::size_t region, bool writable,
            const std::vector<Place>& parts, SourceRange at) {
            Instruction op{InstructionKind::Observe, p, at, writable ? "borrow-mut" : "borrow"};
            op.region = region;
            for (const auto& part : parts) op.inputs.push_back({part, Access::Address});
            heldArguments[region].push_back({p, at, writable});
            emit(std::move(op));
        }

        inline void assign(Place p, std::string op, SourceRange at, std::vector<Operand> args = {}, std::optional<DeclarationRef> target = {}) {
            emit({InstructionKind::Assign, std::move(p), at, std::move(op), std::move(args), target});
        }

        inline Place value(SemanticTypeID type, std::string op, SourceRange at, std::vector<Operand> args = {}, std::optional<DeclarationRef> target = {}) {
            auto output = temp(type, at);
            assign(output, std::move(op), at, std::move(args), target);
            return output;
        }

        inline Place snapshot(Place src, SourceRange at, bool consume = false) {
            auto dst = temp(types.table.valueType(src.type), at);
            fn.locals[dst.local].owned = consume || implicitDup(src.type);
            assign(dst, consume ? "capture-value" : "read", at, {consume ? take(src) : Operand{src}});
            return dst;
        }

        inline Place captureStorage(Place source, SourceRange at) {
            const auto saved = snapshot(source, at);
            capturedStorage.emplace(saved.local, CapturedStorage{std::move(source), storageWrites.size()});
            return saved;
        }

        inline void implicitCopy(ExprID id, const Place& source) {
            if (!recordImplicitCopies || info(id).category != ValueCategory::Place || !info(id).conversions.empty() || !implicitDup(source.type)) return;
            const auto& local = fn.locals[source.local];
            if (local.temporary && !local.global && source.path.empty()) return;
            program.implicitCopies[{ast.file, id.index}].insert(instance);
        }

        inline void check(std::string op, SourceRange at, std::vector<Operand> args, std::optional<SemanticTypeID> checkedType = {}) {
            const auto ok = block(), failure = block();
            fn.blocks[failure].exit = Exit{ExitKind::Panic, at, {}, {}, op};
            Exit exit{ExitKind::Check, at, {ok, failure}, std::move(args), std::move(op)};
            exit.checkedType = checkedType;
            end(std::move(exit));
            current = ok;
        }

        inline void arithmetic(const std::string& op, SemanticTypeID type, SourceRange at, const std::vector<Operand>& args) {
            if (!args.empty() && types.table[types.table.valueType(args.front().place.type)].form == TypeForm::Pointer) return;
            const auto& name = types.table[types.table.valueType(type)].name;
            if (!TypeTable::width(name) || name.front() == 'f') return;
            if (op == "/" || op == "%" || (checkedArithmetic && (op == "+" || op == "-" || op == "*" || op == "<<" || op == ">>" || op == "++" || op == "--")))
                check(op, at, args, type);
        }

    public:
        inline MIRBuilder(
            const NameIndex& index,
            const Interner& names,
            const ProgramTypes& types,
            const FileNames& resolved,
            DeclarationRef ref,
            std::optional<std::size_t> specialization,
            Options options,
            Program& program,
            bool definition = false,
            llvm::function_ref<void()> checkpoint = {}
        ) :
            index(index),
            names(names),
            types(types),
            program(program),
            records(program.records),
            diagnostics(program.diagnostics),
            ast(index.files.at(ref.file)->ast),
            resolved(resolved),
            instance(specialization ? &types.instances[*specialization] : nullptr),
            bindings(instance ? instance->declarations : types.files.at(ref.file).declarations),
            fn{ref, {}, specialization, {}},
            checkedArithmetic(options.checkWrappable),
            recordImplicitCopies(options.recordImplicitCopies),
            recordCleanupSites(options.cleanupFiles && options.cleanupFiles->contains(ref.file)),
            definition(definition),
            checkpoint(checkpoint)
        {}
    };
} // namespace AOO::Frontend::MIR