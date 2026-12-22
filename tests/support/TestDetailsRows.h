#pragma once

#include <algorithm>
#include <string_view>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/World.h"

namespace plana::test {

// The row of ComponentName's header in the Editor's Details list of Entity while every section is open: each component
// with a saved field (or none at all) has a header, then one row per saved field.
[[nodiscard]] inline u32 FindDetailsHeaderRow(
    const world::World& World,
    world::EntityId Entity,
    std::string_view ComponentName
) {
    u32 Row = 0;
    for (const world::IComponentPool* Pool : World.GetEntityComponentPools(Entity)) {
        const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
        if (Component.Name == ComponentName) {
            break;
        }
        const auto Saved =
            static_cast<u32>(std::ranges::count_if(Component.Fields, [](const core::FieldDescriptor& Field) {
                return Field.PassesFilter(core::FieldFilter::Saved);
            }));
        if (!Pool->HasWriteOwner() && (Saved > 0u || Component.Fields.empty())) {
            Row += 1u + Saved;
        }
    }
    return Row;
}

}  // namespace plana::test
