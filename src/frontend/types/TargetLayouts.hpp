#pragma once

#include <functional>
#include <limits>
#include <set>
#include <stdexcept>

#include "semanticTypes.hpp"

namespace AOO::Frontend {
    struct Layout {
        std::uint64_t size = 0;
        unsigned alignment = 1;
        std::vector<std::uint64_t> offsets{};
    };

    // Object layout for x86_64-windows-msvc, independent of LLVM's type system.
    struct LayoutMembers {
        std::optional<SemanticTypeID> tag;
        std::vector<SemanticTypeID> elements;
    };

    struct TargetLayouts {
    private:
        std::function<std::optional<LayoutMembers>(SemanticTypeID)> members;
        const TypeTable& types;
        std::map<SemanticTypeID, Layout> known;
        std::set<SemanticTypeID> pending;

        static inline std::uint64_t add(std::uint64_t a, std::uint64_t b) {
            if (a > std::numeric_limits<std::uint64_t>::max() - b) throw std::runtime_error("object size exceeds the target address space");
            return a + b;
        }
        static inline std::uint64_t align(std::uint64_t bytes, unsigned n) { return add(bytes, (0 - bytes) % n); }
        static inline void append(Layout& into, const Layout& field) {
            into.alignment = std::max(into.alignment, field.alignment);
            auto offset = align(into.size, field.alignment);
            into.offsets.push_back(offset);
            into.size = add(offset, field.size);
        }
        inline Layout compute(SemanticTypeID id) {
            const auto& t = types[id];
            switch (t.form) {
                case TypeForm::TraitImplementation: return {1, 1};
                case TypeForm::Primitive: {
                    if (t.name == "void" || t.name == "^") return {};
                    unsigned bytes = t.name == "bool" ? 1 : TypeTable::width(t.name) / 8;
                    if (bytes) return {bytes, bytes};
                    break;
                }
                case TypeForm::Nullable: return get(t.parts.front());
                case TypeForm::Literal: return {8, 8};
                case TypeForm::Pointer:
                    if (types.pointedTrait(id) != TypeTable::deferred) return {16, 8, {0, 8}};
                    return {8, 8};
                case TypeForm::Closure: {
                    Layout closure{8, 8, {0}};
                    if (!t.captures.empty()) {
                        const auto group = captureGroup(t.captures);
                        append(closure, group);
                        for (std::size_t i = 1; i < group.offsets.size(); ++i)
                            closure.offsets.push_back(add(closure.offsets[1], group.offsets[i]));
                    }
                    closure.size = align(closure.size, closure.alignment);
                    return closure;
                }
                case TypeForm::Slice:
                case TypeForm::Function: return {16, 8, {0, 8}};
                case TypeForm::Iterator: return {8, 8};
                case TypeForm::Range:
                case TypeForm::InclusiveRange: {
                    Layout r;
                    append(r, get(t.parts.front()));
                    append(r, get(t.parts.front()));
                    return r;
                }
                case TypeForm::Array: {
                    if (!t.length) break;
                    if (!*t.length) return {};
                    const auto& element = get(t.parts.front());
                    if (element.size > std::numeric_limits<std::uint64_t>::max() / *t.length) throw std::runtime_error("array exceeds the target address space");
                    return {element.size * *t.length, element.alignment};
                }
                case TypeForm::Nominal: {
                    auto record = members(id);
                    if (!record) break;
                    Layout r;
                    if (record->tag) {
                        append(r, get(*record->tag));
                        Layout payload;
                        for (const auto v : record->elements)
                            if (v != TypeTable::deferred) {
                                const auto& p = get(v);
                                payload.size = std::max(payload.size, p.size);
                                payload.alignment = std::max(payload.alignment, p.alignment);
                            }
                        append(r, payload);
                    }
                    else
                        for (const auto field : record->elements) append(r, get(field));
                    r.size = align(r.size, r.alignment);
                    return r;
                }
                default: break;
            }
            throw std::runtime_error("no concrete layout for " + types.spelling(id));
        }

    public:
        inline TargetLayouts(const TypeTable& types, std::function<std::optional<LayoutMembers>(SemanticTypeID)> members) :
            members(std::move(members)),
            types(types)
        {}
        inline Layout captureGroup(const std::vector<SemanticTypeID>& captures) {
            Layout group;
            for (auto capture : captures) append(group, get(capture));
            group.size = align(group.size, group.alignment);
            return group;
        }
        inline Layout functionBlock(const Layout& group) {
            Layout block;
            append(block, {8, 8});
            append(block, {8, 8});
            append(block, group);
            block.size = align(block.size, block.alignment);
            return block;
        }
        // All supported x64 layouts have alignment at most that of a pointer.
        inline Layout functionBlockPrefix() { return functionBlock({0, 8}); }
        inline const Layout& get(SemanticTypeID id) {
            id = types.valueType(id);
            if (auto it = known.find(id); it != known.end()) return it->second;
            if (!pending.insert(id).second) throw std::runtime_error("recursive value layout for " + types.spelling(id));
            auto layout = compute(id);
            pending.erase(id);
            return known.emplace(id, std::move(layout)).first->second;
        }
    };
} // namespace AOO::Frontend