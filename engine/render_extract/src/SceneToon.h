#pragma once

#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"

namespace plana::render_extract {

// The scene's toon look: the ToonComponent on its first environment entity (none = the component defaults). Source is
// a World or a system view reading EnvironmentComponent and ToonComponent.
template <typename SourceType>
[[nodiscard]] ToonComponent FindSceneToon(const SourceType& Source) {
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
