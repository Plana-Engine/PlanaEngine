#include "plana/gameplay/Interaction.h"

#include <algorithm>
#include <string>

#include "GameplayWriteKey.h"
#include "plana/core/Math.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& InteractableComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractableComponent>("Interactable", "Something a player can look at and use")
            .Field(
                "Prompt",
                &InteractableComponent::Prompt,
                core::FieldFlags::Default,
                "Localization string-table key of the prompt shown while it is focused"
            )
            .Field(
                "MaxDistanceM",
                &InteractableComponent::MaxDistanceM,
                core::FieldFlags::Default,
                "How close the interactor must be"
            )
            .AtLeast(0.0)
            .Field("Enabled", &InteractableComponent::Enabled, core::FieldFlags::Default, "Off: not interactable")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractorComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractorComponent>("Interactor", "A character that uses interactables")
            .Field(
                "ReachM",
                &InteractorComponent::ReachM,
                core::FieldFlags::Default,
                "Farthest an interactable can be from the interactor"
            )
            .AtLeast(0.0)
            .Field(
                "ProbeRadiusM",
                &InteractorComponent::ProbeRadiusM,
                core::FieldFlags::Default,
                "Radius of the look sweep"
            )
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractorRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractorRuntimeComponent>(
            "InteractorRuntime",
            "The interactable the interactor focuses this tick and its prompt key (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("Focused", &InteractorRuntimeComponent::Focused, Telemetry)
            .Field("Prompt", &InteractorRuntimeComponent::Prompt, Telemetry)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractionMessage>("InteractionMessage", "A player used the interactable they focus")
            .Field("Player", &InteractionMessage::Player, core::FieldFlags::Default, "Uuid of the player")
            .Field(
                "Interactor",
                &InteractionMessage::Interactor,
                core::FieldFlags::Default,
                "Uuid of the character that interacts"
            )
            .Field("Target", &InteractionMessage::Target, core::FieldFlags::Default, "Uuid of the interactable used")
            .Build();
    return Descriptor;
}

void RegisterInteractionTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<InteractableComponent>();
    TargetWorld.RegisterComponent<InteractorComponent>();
    TargetWorld.RegisterComponent<InteractorRuntimeComponent>();
    TargetWorld.RegisterMessage<InteractionMessage>();
}

namespace {

// The engine's default input context names it (platform::InputActionMap::ResetDefaults).
constexpr core::StringId InteractAction = "interact"_id;

using InteractionWorld = world::SystemWorld<
    world::Reads<
        InteractableComponent,
        InteractorComponent,
        PlayerComponent,
        PlayerInputs,
        world::FixedTime,
        world::ActiveCamera,
        world::GlobalTransformComponent,
        physics::PhysicsWorld>,
    world::Writes<InteractorRuntimeComponent, InteractionMessage>>;

// The interactable the interactor at InteractorPosition looks at through Camera, within reach of both; invalid when
// none.
world::EntityId FindFocus(
    const InteractionWorld& World,
    const world::GlobalTransformComponent& Camera,
    world::EntityId InteractorEntity,
    const core::WorldPosition64& InteractorPosition,
    const InteractorComponent& Interactor
) {
    // The look starts at the camera and runs past the interactor by its reach (a third-person camera sits behind).
    const f64 LookLengthM = Camera.Position.DistanceTo(InteractorPosition) + static_cast<f64>(Interactor.ReachM);
    const core::Vec3 Forward = Camera.GetForward();
    const physics::SweepHit Hit = World.GetResource<physics::PhysicsWorld>().SweepSphereClosest(
        physics::SphereSweepQuery{
            .Start = Camera.Position,
            .End = Camera.Position.Translated(core::DVec3(Forward) * LookLengthM),
            .Radius = Interactor.ProbeRadiusM,
            .IgnoreEntity1 = InteractorEntity,
        }
    );
    if (!Hit.Hit) {
        return {};
    }
    const auto* Interactable = World.TryGet<InteractableComponent>(Hit.Entity);
    if (Interactable == nullptr || !Interactable->Enabled) {
        return {};
    }
    const f64 ReachM = static_cast<f64>(std::min(Interactor.ReachM, Interactable->MaxDistanceM));
    return Hit.ContactPoint.DistanceTo(InteractorPosition) <= ReachM ? Hit.Entity : world::EntityId{};
}

void StepInteraction(InteractionWorld& World) {
    const world::EntityId CameraEntity = world::ActiveCameraOf(World);
    const auto* Camera = CameraEntity.IsValid() ? World.TryGet<world::GlobalTransformComponent>(CameraEntity) : nullptr;
    const PlayerInputs& Inputs = World.GetResource<PlayerInputs>();
    // A press on a paused tick belongs to the pause menu or the tool, and the game systems that read the message do
    // not run.
    const bool IsPaused = World.GetResource<world::FixedTime>().IsPaused();

    World.Each<InteractorComponent, InteractorRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const InteractorComponent& Interactor,
            InteractorRuntimeComponent& Focus,
            const world::GlobalTransformComponent& Transform) {
            const world::EntityId Target = Camera != nullptr
                ? FindFocus(World, *Camera, Entity, Transform.Position, Interactor)
                : world::EntityId{};
            Focus.Focused = Target.IsValid() ? World.MakeRef(Target) : world::EntityRef{};
            Focus.Prompt = Target.IsValid() ? World.TryGet<InteractableComponent>(Target)->Prompt : std::string{};
            if (!Target.IsValid() || IsPaused) {
                return;
            }
            const world::EntityId PlayerEntity = FindControllingPlayer(World, Entity);
            const auto* Player = PlayerEntity.IsValid() ? World.TryGet<PlayerComponent>(PlayerEntity) : nullptr;
            if (Player != nullptr && Inputs.ForPlayer(*Player).WasActionPressed(InteractAction)) {
                World.WriteMessage(
                    InteractionMessage{
                        .Player = World.MakeRef(PlayerEntity),
                        .Interactor = World.MakeRef(Entity),
                        .Target = Focus.Focused,
                    }
                );
            }
        }
    );
}

}  // namespace

core::Result<void> AddInteractionSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.interaction", .Stage = world::SystemStage::PostPhysics},
            &StepInteraction,
            GameplayWrite
        )
    );
}

}  // namespace plana::gameplay
