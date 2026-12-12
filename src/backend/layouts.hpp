#pragma once

#include "mir/mir.hpp"
#include "types/TargetLayouts.hpp"

namespace AOO::Backend {
    struct Layouts : TargetLayouts {
        inline Layouts(const MIR::Program& mir, const TypeTable& types) :
            TargetLayouts(
                types,
                [&mir](SemanticTypeID id) -> std::optional<LayoutMembers> {
                    const auto found = mir.records.find(id);
                    if (found == mir.records.end()) return {};
                    const auto& record = found->second;
                    LayoutMembers result{record.tag, {}};
                    if (record.tag) {
                        for (const auto& variant : record.variants) result.elements.push_back(variant.payload);
                    }
                    else for (const auto& field : record.fields) result.elements.push_back(field.type);
                    return result;
                }
            )
        {}
    };
} // namespace AOO::Backend