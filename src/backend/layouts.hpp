#pragma once

#include "mir/mir.hpp"
#include "types/TargetLayouts.hpp"

namespace AOO::Backend {
    struct Layouts : Frontend::TargetLayouts {
        inline Layouts(const Frontend::MIR::Program& mir, const Frontend::TypeTable& types) :
            Frontend::TargetLayouts(
                types,
                [&mir](Frontend::SemanticTypeID id) -> std::optional<Frontend::LayoutMembers> {
                    const auto found = mir.records.find(id);
                    if (found == mir.records.end()) return {};
                    const auto& record = found->second;
                    Frontend::LayoutMembers result{record.tag, {}};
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