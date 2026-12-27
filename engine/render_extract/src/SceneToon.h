#pragma once

#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"

namespace plana::render_extract {

template <typename SourceType>
[[nodiscard]] ToonComponent GetSceneToonOrDefault(const SourceType& Source) {
    ToonComponent Found{};
    bool Seen = false;
    Source.template Each<world::EnvironmentComponent>([&](world::EntityId Entity, const world::EnvironmentComponent&) {
        if (Seen) {
            return;
        }
        Seen = true;
        if (const auto* const Toon = Source.template TryGet<ToonComponent>(Entity); Toon != nullptr) {
            Found = *Toon;
        }
    });
    return Found;
}

}  // namespace plana::render_extract
