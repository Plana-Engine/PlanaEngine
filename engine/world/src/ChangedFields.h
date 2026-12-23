#pragma once

#include <string_view>
#include <utility>

#include "plana/core/Json.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/World.h"

namespace plana::world {

// The patch that turns the component's Old fields into New: a field that New left out goes back to its default.
[[nodiscard]] inline core::Json FindChangedFields(
    const World& Registry,
    std::string_view ComponentName,
    const core::Json& Old,
    const core::Json& New
) {
    core::Json Changed = core::Json::MakeObject();
    for (const auto& [Key, Value] : New.Members()) {
        if (const core::Json* const OldValue = Old.Find(Key); OldValue == nullptr || *OldValue != Value) {
            Changed[Key] = Value;
        }
    }
    const IComponentPool* const Pool = Registry.FindPoolByName(ComponentName);
    const core::Json Defaults = Pool != nullptr ? Pool->SerializeDefaultJson() : core::Json::MakeObject();
    for (const auto& [Key, DefaultValue] : Defaults.Members()) {
        if (Old.Contains(Key) && !New.Contains(Key)) {
            Changed[Key] = DefaultValue;
        }
    }
    return Changed;
}

}  // namespace plana::world
