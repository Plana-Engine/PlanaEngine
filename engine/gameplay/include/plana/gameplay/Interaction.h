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

// Something a player can use.
struct InteractableComponent {
    // Localization string-table key of the prompt the UI shows while it is focused ("prompt.open_door").
    std::string Prompt;
    // How close the interactor must be: the look hit counts only within this distance of it (and within its reach).
    f32 MaxDistanceM = 2.0f;
    // Off: looked through as if it were not interactable (a locked-for-good door, a used switch).
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The character that uses interactables; the player steering it (FindControllingPlayer) presses "interact".
struct InteractorComponent {
    // Farthest an interactable can be from the interactor.
    f32 ReachM = 2.5f;
    // Radius of the look sweep, so a thin handle or a small item is easy to aim at.
    f32 ProbeRadiusM = 0.1f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

// What the interactor focuses on this tick (runtime only, never saved): gameplay.interaction adds it and is its only
// writer; the UI reads Prompt.
struct InteractorRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = InteractorComponent;

    // The focused interactable; unset when nothing in reach is looked at.
    world::EntityRef Focused{};
    // Its InteractableComponent::Prompt key; empty when nothing is focused.
    std::string Prompt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Written by gameplay.interaction on the tick a player presses "interact" while their interactor focuses Target.
struct InteractionMessage {
    using IsMessage = std::true_type;

    // The player (PlayerComponent) who pressed it, the character that interacts and the interactable used.
    world::EntityRef Player{};
    world::EntityRef Interactor{};
    world::EntityRef Target{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers the interaction components and InteractionMessage (Runtime::RegisterEngineComponents).
void RegisterInteractionTypes(world::World& TargetWorld);

// The interaction system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   gameplay.interaction (PostPhysics): after world.sync_camera_transforms, so the look starts where the camera is
[[nodiscard]] core::Result<void> AddInteractionSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
