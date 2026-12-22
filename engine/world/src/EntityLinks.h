#pragma once

#include <format>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/World.h"

namespace plana::world {

// Visit(ComponentName, FieldLabel, Slot) for every JSON value of Components ({component name: fields}) that holds an
// entity link, set or not: a link field, an element of a link list ("field[2]") or a value of a link map ("field.key").
template <typename JsonType, typename VisitFunction>
void ForEachEntityLink(const World& ComponentSource, JsonType& Components, VisitFunction&& Visit) {
    for (const auto& [ComponentName, Unused] : std::as_const(Components).Members()) {
        const IComponentPool* const Pool = ComponentSource.FindPoolByName(ComponentName);
        auto* const Payload = Components.Find(ComponentName);
        if (Pool == nullptr || Payload == nullptr) {
            continue;
        }
        for (const core::FieldDescriptor& Field : Pool->GetTypeDescriptor().Fields) {
            auto* const Value = Payload->Find(Field.JsonKey);
            if (Value == nullptr) {
                continue;
            }
            if (Field.Kind == core::FieldKind::Uuid) {
                Visit(ComponentName, Field.JsonKey, *Value);
            } else if (Field.Kind == core::FieldKind::Array && Field.ElementKind == core::FieldKind::Uuid) {
                usize Index = 0;
                for (JsonType& Element : Value->Elements()) {
                    Visit(ComponentName, std::format("{}[{}]", Field.JsonKey, Index++), Element);
                }
            } else if (Field.Kind == core::FieldKind::Object && Field.ElementKind == core::FieldKind::Uuid) {
                std::vector<std::string> Keys;
                for (const auto& [MapKey, MapValue] : std::as_const(*Value).Members()) {
                    Keys.push_back(MapKey);
                }
                for (const std::string& Key : Keys) {
                    Visit(ComponentName, std::format("{}.{}", Field.JsonKey, Key), *Value->Find(Key));
                }
            }
        }
    }
}

}  // namespace plana::world
