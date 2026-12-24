#pragma once

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/World.h"

namespace plana::world {

// A link field, a list of links or a map of links.
[[nodiscard]] inline bool HoldsEntityLinks(const core::FieldDescriptor& Field) noexcept {
    return Field.Kind == core::FieldKind::EntityRef || Field.ElementKind == core::FieldKind::EntityRef;
}

// Visit(FieldLabel, Slot) for every JSON value of a type's Fields that holds an entity link, set or not: a link field,
// an element of a link list ("field[2]") or a value of a link map ("field.key").
template <typename JsonType, typename VisitFunction>
void ForEachEntityLinkOf(const core::TypeDescriptor& Type, JsonType& Fields, VisitFunction&& Visit) {
    for (const core::FieldDescriptor& Field : Type.Fields) {
        auto* const Value = HoldsEntityLinks(Field) ? Fields.Find(Field.JsonKey) : nullptr;
        if (Value == nullptr) {
            continue;
        }
        if (Field.Kind == core::FieldKind::EntityRef) {
            Visit(Field.JsonKey, *Value);
        } else if (Field.Kind == core::FieldKind::Array) {
            usize Index = 0;
            for (JsonType& Element : Value->Elements()) {
                Visit(std::format("{}[{}]", Field.JsonKey, Index++), Element);
            }
        } else {
            std::vector<std::string> Keys;
            for (const auto& [MapKey, MapValue] : std::as_const(*Value).Members()) {
                Keys.push_back(MapKey);
            }
            for (const std::string& Key : Keys) {
                Visit(std::format("{}.{}", Field.JsonKey, Key), *Value->Find(Key));
            }
        }
    }
}

// The same for Components ({component name: fields}), as Visit(ComponentName, FieldLabel, Slot).
template <typename JsonType, typename VisitFunction>
void ForEachEntityLink(const World& ComponentSource, JsonType& Components, VisitFunction&& Visit) {
    for (const auto& [ComponentName, Unused] : std::as_const(Components).Members()) {
        const IComponentPool* const Pool = ComponentSource.FindPoolByName(ComponentName);
        auto* const Fields = Components.Find(ComponentName);
        if (Pool == nullptr || Fields == nullptr) {
            continue;
        }
        ForEachEntityLinkOf(Pool->GetTypeDescriptor(), *Fields, [&](std::string_view FieldLabel, JsonType& Slot) {
            Visit(ComponentName, FieldLabel, Slot);
        });
    }
}

}  // namespace plana::world
