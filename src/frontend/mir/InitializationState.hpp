#pragma once

#include <array>
#include <bit>
#include <cassert>
#include <map>
#include <memory>
#include <variant>

#include "mir.hpp"

namespace AOO::Frontend::MIR {
    enum struct Initialization { Dead, Uninitialized, Initialized, Voided, Conflict };
    using Path = std::vector<std::string>;
    struct LocalState {
        Initialization base = Initialization::Dead;
        using Parts = std::map<Path, Initialization>;
        std::optional<Parts> overrides{};
        inline bool operator==(const LocalState&) const = default;

        inline const Parts& parts() const {
            static const Parts empty;
            return overrides ? *overrides : empty;
        }
        inline Initialization at(const Path& path) const {
            if (!overrides) return base;
            auto current = path;
            while (!current.empty()) {
                if (auto it = overrides->find(current); it != overrides->end()) return it->second;
                current.pop_back();
            }
            return base;
        }
        static inline bool inside(const Path& path, const Path& parent) {
            return path.size() >= parent.size() && std::equal(parent.begin(), parent.end(), path.begin());
        }
        inline bool partial(const Path& path) const {
            return overrides && std::ranges::any_of(*overrides, [&](const auto& p) { return inside(p.first, path) && p.second != at(path); });
        }
        inline void set(const Path& path, Initialization state) {
            if (path.empty()) {
                overrides.reset();
                base = state;
                return;
            }
            if (overrides) {
                std::erase_if(*overrides, [&](const auto& p) { return inside(p.first, path); });
                if (overrides->empty()) overrides.reset();
            }
            if (at(path) != state) {
                if (!overrides) overrides.emplace();
                overrides->emplace(path, state);
            }
        }
    };

    // Keep small states in a single page. Large states share a radix index
    // as well as the pages, so a write copies just one path from the root.
    class InitializationState {
        static constexpr unsigned pageBits = 5;
        static constexpr std::size_t pageSize = 1 << pageBits;
        static constexpr std::size_t mask = pageSize - 1;

        using Page = std::vector<LocalState>;
        struct Index;
        using Pages = std::array<std::shared_ptr<Page>, pageSize>;
        using Branches = std::array<std::shared_ptr<Index>, pageSize>;
        struct Index {
            std::variant<Pages, Branches> children;

            inline explicit Index(unsigned shift) {
                if (shift > pageBits) children.emplace<Branches>();
            }
        };

        std::shared_ptr<Page> small;
        std::shared_ptr<Index> root;
        std::size_t count = 0;
        // Resizing a detached state adds dead locals after its original defaults.
        std::size_t defaultEnd = 0;
        Initialization fill = Initialization::Dead;
        unsigned shift = 0;

        inline const LocalState& defaultAt(LocalID id) const {
            static const std::array defaults{
                LocalState{Initialization::Dead}, LocalState{Initialization::Uninitialized},
                LocalState{Initialization::Initialized}, LocalState{Initialization::Voided},
                LocalState{Initialization::Conflict}
            };
            return defaults[static_cast<std::size_t>(id < defaultEnd ? fill : Initialization::Dead)];
        }

        template <typename T, typename... Args>
        static inline T& writable(std::shared_ptr<T>& node, Args&&... args) {
            if (!node) node = std::make_shared<T>(std::forward<Args>(args)...);
            else if (node.use_count() != 1) node = std::make_shared<T>(*node);
            return *node;
        }

        inline const Page* findPage(LocalID id) const {
            if (!shift) return small.get();
            const auto* node = root.get();
            for (auto level = shift; node; level -= pageBits) {
                const auto child = (id >> level) & mask;
                if (level == pageBits) return std::get<Pages>(node->children)[child].get();
                node = std::get<Branches>(node->children)[child].get();
            }
            return nullptr;
        }

        inline std::shared_ptr<Page>& pageForWrite(LocalID id) {
            if (!shift) return small;
            auto* slot = &root;
            for (auto level = shift;; level -= pageBits) {
                auto& index = writable(*slot, level);
                const auto child = (id >> level) & mask;
                if (level == pageBits) return std::get<Pages>(index.children)[child];
                slot = &std::get<Branches>(index.children)[child];
            }
        }

        inline const LocalState& fromPage(const Page* page, LocalID id) const {
            const auto offset = id & mask;
            return page && offset < page->size() ? (*page)[offset] : defaultAt(id);
        }

        inline bool sameDefaults(const InitializationState& other, LocalID begin) const {
            return (fill == other.fill && defaultEnd == other.defaultEnd)
                || begin >= std::max(defaultEnd, other.defaultEnd);
        }

        inline void visitPage(const Page* left, const Page* right, const InitializationState& other,
            LocalID begin, auto& visit) const {
            if (left == right && sameDefaults(other, begin)) return;
            const auto length = std::min(pageSize, count - begin);
            for (LocalID id = begin; id - begin < length; ++id) {
                const auto& old = fromPage(left, id);
                const auto& incoming = other.fromPage(right, id);
                if (old != incoming) visit(id, old, incoming);
            }
        }

        inline void visitIndex(const Index* left, const Index* right, const InitializationState& other,
            LocalID begin, unsigned level, auto& visit) const {
            if (left == right && sameDefaults(other, begin)) return;
            const auto last = std::min(mask, (count - 1 - begin) >> level);
            if (level == pageBits) {
                const auto* a = left ? &std::get<Pages>(left->children) : nullptr;
                const auto* b = right ? &std::get<Pages>(right->children) : nullptr;
                for (std::size_t i = 0; i <= last; ++i)
                    visitPage(a ? (*a)[i].get() : nullptr, b ? (*b)[i].get() : nullptr, other, begin + (i << level), visit);
                return;
            }
            const auto* a = left ? &std::get<Branches>(left->children) : nullptr;
            const auto* b = right ? &std::get<Branches>(right->children) : nullptr;
            for (std::size_t i = 0; i <= last; ++i)
                visitIndex(a ? (*a)[i].get() : nullptr, b ? (*b)[i].get() : nullptr, other, begin + (i << level), level - pageBits, visit);
        }

    public:
        InitializationState() = default;

        inline explicit InitializationState(std::size_t size, Initialization initial = Initialization::Dead) :
            defaultEnd(initial == Initialization::Dead ? 0 : size), fill(initial) {
            resize(size);
        }

        inline void resize(std::size_t size) {
            assert(size >= count);
            count = size;
            if (!size) return;
            const auto pageIndexBits = std::bit_width((size - 1) >> pageBits);
            while (shift < pageIndexBits) {
                const auto next = shift + pageBits;
                if (root || small) {
                    auto index = std::make_shared<Index>(next);
                    if (shift) std::get<Branches>(index->children)[0] = std::move(root);
                    else std::get<Pages>(index->children)[0] = std::move(small);
                    root = std::move(index);
                }
                shift = next;
            }
        }

        inline const LocalState& operator[](LocalID id) const {
            assert(id < count);
            return fromPage(findPage(id), id);
        }

        inline void set(LocalID id, const Path& path, Initialization state) {
            assert(id < count);
            if (path.empty()) {
                const auto& old = (*this)[id];
                if (old.base == state && !old.overrides) return;
            }
            auto& page = writable(pageForWrite(id));
            const auto offset = id & mask;
            if (offset >= page.size()) {
                const auto begin = id - offset;
                const auto length = std::min(pageSize, count - begin);
                page.reserve(length);
                while (page.size() < length) page.push_back(defaultAt(begin + page.size()));
            }
            page[offset].set(path, state);
        }

        inline void forEachDifference(const InitializationState& other, auto visit) const {
            assert(count == other.count && shift == other.shift);
            if (!count) return;
            if (shift) visitIndex(root.get(), other.root.get(), other, 0, shift, visit);
            else visitPage(small.get(), other.small.get(), other, 0, visit);
        }
    };
} // namespace AOO::Frontend::MIR