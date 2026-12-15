#pragma once

// Interaction: what a player looks at and can use (doors, drawers, switches, items to pick up). The engine finds the
// focused object and turns the "interact" input action into an InteractionMessage; what using it does (does the key
// fit, open the door) is the game's rule, in a system that reads the message.
//   InteractableComponent   on the object, beside its Collider (physics bodies are root entities)
//   InteractorComponent     on the character a player steers (PlayerComponent::Controlled)
//   gameplay.interaction    each tick: sweeps a sphere from the active camera along its view, past the interactor; when
//                           the first collider it hits is an enabled InteractableComponent within reach, records it in
//                           InteractorRuntimeComponent (Focused and Prompt, which the UI shows) and, when the steering
//                           player pressed "interact", writes an InteractionMessage
//   game system             Reads<InteractionMessage> and acts on Target

#include <string>
#include <type_traits>

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

struct InteractableComponent {
    std::string Prompt;
    f32 MaxDistanceM = 2.0f;
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractorComponent {
    f32 ReachM = 2.5f;
    f32 ProbeRadiusM = 0.1f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

struct InteractorRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = InteractorComponent;

    world::EntityRef Focused{};
    std::string Prompt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionMessage {
    using IsMessage = std::true_type;

    world::EntityRef Player{};
    world::EntityRef Interactor{};
    world::EntityRef Target{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterInteractionTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddInteractionSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
