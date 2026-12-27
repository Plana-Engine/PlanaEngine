#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRecordedLog.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Angle.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Math.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

struct InteractionScene {
    runtime::Runtime Engine;
    world::EntityId Camera{};
    world::EntityId Character{};
    world::EntityId Player{};
    world::EntityId Door{};

    explicit InteractionScene(u32 FixedTickHz = core::DefaultFixedTickHz, gameplay::IGameModule* Module = nullptr) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-interaction");
        Config.DeterministicClock = true;
        Config.Project.FixedTickHz = FixedTickHz;
        REQUIRE(Engine.Initialize(Config, Module));
        world::World& WorldRef = Engine.GetWorld();

        Camera = WorldRef.Spawn("Camera");
        WorldRef.AddOrReplace<world::TransformComponent>(
            Camera,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.6, 3.0}}
        );
        WorldRef.AddOrReplace<world::CameraComponent>(Camera);

        Character = WorldRef.Spawn("Character");
        WorldRef.AddOrReplace<world::TransformComponent>(
            Character,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, 2.0}}
        );
        WorldRef.AddOrReplace<gameplay::InteractorComponent>(Character).ReachM = 3.0f;

        Player = WorldRef.Spawn("Player");
        WorldRef.AddOrReplace<gameplay::PlayerComponent>(Player) =
            gameplay::PlayerComponent{.Slot = 1, .Controlled = WorldRef.MakeRef(Character)};

        Door = WorldRef.Spawn("Door");
        WorldRef.AddOrReplace<world::TransformComponent>(
            Door,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.0, 0.0}}
        );
        WorldRef.AddOrReplace<gameplay::InteractableComponent>(Door) = gameplay::InteractableComponent{
            .Actions = {gameplay::InteractionActionItem{
                .Action = "open"_id,
                .Prompt = "prompt.open_door",
            }},
            .MaxDistanceM = 3.0f,
        };
        WorldRef.AddOrReplace<physics::ColliderComponent>(Door).HalfExtentsM = core::Vec3{0.5f, 1.0f, 0.1f};
    }

    std::vector<gameplay::InteractionMessage> Step() {
        REQUIRE(Engine.StepFrame());
        const std::span<const gameplay::InteractionMessage> Written =
            std::as_const(Engine.GetWorld()).ReadMessages<gameplay::InteractionMessage>();
        return {Written.begin(), Written.end()};
    }

    [[nodiscard]] std::vector<gameplay::InteractionCanceledMessage> ReadCanceled() const {
        const std::span<const gameplay::InteractionCanceledMessage> Written =
            std::as_const(Engine.GetWorld()).ReadMessages<gameplay::InteractionCanceledMessage>();
        return {Written.begin(), Written.end()};
    }

    void SubmitAction(u32 Slot, core::StringId Action, bool Pressed, bool Down) {
        platform::ResolvedInputActions Resolved{};
        Resolved.ActionPressed[Action] = Pressed;
        Resolved.ActionDown[Action] = Down;
        REQUIRE(Engine.SubmitPlayerInput(Slot, Resolved));
    }

    void PressInteract(u32 Slot = 1u, core::StringId Action = "interact"_id) {
        SubmitAction(Slot, Action, true, true);
    }

    void HoldInteract(u32 Slot = 1u, core::StringId Action = "interact"_id) {
        SubmitAction(Slot, Action, false, true);
    }

    [[nodiscard]] const gameplay::InteractorRuntimeComponent& GetFocus(world::EntityId Who = {}) const {
        const world::EntityId Subject = Who.IsValid() ? Who : Character;
        const auto* Focus = std::as_const(Engine.GetWorld()).TryGet<gameplay::InteractorRuntimeComponent>(Subject);
        REQUIRE(Focus != nullptr);
        return *Focus;
    }
};

struct KeyCardComponent {
    bool HasCard = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<KeyCardComponent>("Test credential component")
                                                           .Field("HasCard", &KeyCardComponent::HasCard)
                                                           .Build();
        return Descriptor;
    }
};

using OverrideDoorWorld = gameplay::GameWorld<
    world::Reads<KeyCardComponent, gameplay::InteractorRuntimeComponent>,
    world::Writes<gameplay::InteractorAffordancesComponent>>;

void EvaluateKeyCardOverrides(OverrideDoorWorld& World) {
    World.Each<KeyCardComponent, gameplay::InteractorRuntimeComponent, gameplay::InteractorAffordancesComponent>(
        [&](world::EntityId /*Entity*/,
            const KeyCardComponent& Card,
            const gameplay::InteractorRuntimeComponent& Runtime,
            gameplay::InteractorAffordancesComponent& Affordances) {
            Affordances.Target = Runtime.Candidate;
            Affordances.Overrides.clear();
            if (!World.Resolve(Runtime.Candidate).IsValid()) {
                return;
            }
            if (Card.HasCard) {
                Affordances.Overrides.push_back(
                    gameplay::InteractionOverrideItem{
                        .Action = "unlock"_id,
                        .Availability = gameplay::InteractionAvailability::Available,
                        .Prompt = "prompt.swipe_card",
                    }
                );
            } else {
                Affordances.Overrides.push_back(
                    gameplay::InteractionOverrideItem{
                        .Action = "unlock"_id,
                        .Availability = gameplay::InteractionAvailability::Disabled,
                        .DisabledReason = "prompt.card_required",
                    }
                );
            }
        }
    );
}

class AffordanceOverrideGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "affordance_override_test";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterComponent<KeyCardComponent>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add(
            {.Name = "affordance_override_test.evaluate_cards",
             .Stage = world::SystemStage::Gameplay,
             .Before = {"gameplay.interaction"}},
            EvaluateKeyCardOverrides
        );
    }
};

world::EntityId SpawnInteractingNpc(world::World& World, std::string_view Name, core::Uuid Id, f64 RightM) {
    const world::EntityId Npc = World.SpawnWithUuid(Name, Id);
    World.AddOrReplace<world::TransformComponent>(
        Npc,
        world::TransformComponent{.Position = core::WorldPosition64{RightM, 0.0, 1.5}}
    );
    World.AddOrReplace<gameplay::InteractorComponent>(Npc).ProbeMode = gameplay::InteractionProbeMode::Manual;
    return Npc;
}

world::EntityId SpawnChair(
    world::World& WorldRef,
    gameplay::InteractionActionItem Action,
    gameplay::InteractionSlotItem Slot
) {
    const world::EntityId Chair = WorldRef.Spawn("Chair");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Chair,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.5, 0.5}}
    );
    WorldRef.AddOrReplace<physics::ColliderComponent>(Chair).HalfExtentsM = core::Vec3{0.35f, 0.5f, 0.35f};
    WorldRef.AddOrReplace<gameplay::InteractableComponent>(Chair) = gameplay::InteractableComponent{
        .Actions = {std::move(Action)},
        .Slots = {std::move(Slot)},
        .MaxDistanceM = 3.0f,
    };
    return Chair;
}

}  // namespace

TEST_CASE(
    "An interactor focuses the interactable its player looks at and interact names the target and action",
    "[gameplay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();

    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == Scene.Door);
    CHECK(Scene.GetFocus().SelectedAction == "open"_id);
    CHECK(Scene.GetFocus().Prompt == "prompt.open_door");

    Scene.PressInteract();
    const std::vector<gameplay::InteractionMessage> Used = Scene.Step();
    REQUIRE(Used.size() == 1u);
    CHECK(WorldRef.Resolve(Used.front().Player) == Scene.Player);
    CHECK(WorldRef.Resolve(Used.front().Interactor) == Scene.Character);
    CHECK(WorldRef.Resolve(Used.front().Target) == Scene.Door);
    CHECK(Used.front().Action == "open"_id);
    CHECK(Scene.Step().empty());

    WorldRef.Get<gameplay::InteractableComponent>(Scene.Door).MaxDistanceM = 1.0f;
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    CHECK_FALSE(Scene.GetFocus().Focused.Id.IsValid());
    CHECK(Scene.GetFocus().Prompt.empty());
}

TEST_CASE("An override that changes only the prompt leaves a disabled action disabled", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<gameplay::InteractableComponent>(Scene.Door).Actions = {
        gameplay::InteractionActionItem{
            .Action = "open"_id,
            .Prompt = "prompt.open_door",
            .Availability = gameplay::InteractionAvailability::Disabled,
        },
    };
    WorldRef.AddOrReplace<gameplay::InteractorAffordancesComponent>(Scene.Character) = {
        .Target = WorldRef.MakeRef(Scene.Door),
        .Overrides = {{.Action = "open"_id, .Prompt = "prompt.jammed_door"}},
    };
    CHECK(Scene.Step().empty());
    CHECK(Scene.GetFocus().Prompt == "prompt.jammed_door");
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
}

TEST_CASE("A disabled interactable, a character no player steers and no camera focus or send nothing", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();

    WorldRef.Get<gameplay::InteractableComponent>(Scene.Door).Enabled = false;
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    CHECK_FALSE(Scene.GetFocus().Focused.Id.IsValid());

    WorldRef.Get<gameplay::InteractableComponent>(Scene.Door).Enabled = true;
    WorldRef.Get<gameplay::PlayerComponent>(Scene.Player).Controlled = {};
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == Scene.Door);

    WorldRef.Get<world::CameraComponent>(Scene.Camera).IsActive = false;
    CHECK(Scene.Step().empty());
    CHECK_FALSE(Scene.GetFocus().Focused.Id.IsValid());
}

TEST_CASE("A press on a paused tick sends no interaction", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    CHECK(Scene.Step().empty());
    Scene.Engine.SetSimulationPaused(true);
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    CHECK(Scene.Engine.GetWorld().Resolve(Scene.GetFocus().Focused) == Scene.Door);
    Scene.Engine.SetSimulationPaused(false);
    Scene.PressInteract();
    CHECK(Scene.Step().size() == 1u);
}

TEST_CASE(
    "Multiple options on one target sort by priority, cycle, trigger by secondary input and hide or disable cleanly",
    "[gameplay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();

    auto& Interactable = WorldRef.Get<gameplay::InteractableComponent>(Scene.Door);
    Interactable.Actions = {
        gameplay::InteractionActionItem{
            .Action = "inspect"_id,
            .Prompt = "prompt.inspect",
            .InputAction = "interact_alternate"_id,
            .Priority = 1,
        },
        gameplay::InteractionActionItem{
            .Action = "take"_id,
            .Prompt = "prompt.take",
            .InputAction = "interact"_id,
            .Priority = 10,
        },
        gameplay::InteractionActionItem{
            .Action = "secret"_id,
            .Prompt = "prompt.secret",
            .Availability = gameplay::InteractionAvailability::Hidden,
            .Priority = 100,
        },
    };

    CHECK(Scene.Step().empty());
    REQUIRE(Scene.GetFocus().Options.size() == 2u);
    CHECK(Scene.GetFocus().SelectedAction == "take"_id);
    CHECK(Scene.GetFocus().Prompt == "prompt.take");

    Scene.PressInteract(1u, "interact_alternate"_id);
    std::vector<gameplay::InteractionMessage> Used = Scene.Step();
    REQUIRE(Used.size() == 1u);
    CHECK(Used.front().Action == "inspect"_id);

    Scene.PressInteract(1u, "interact_next"_id);
    CHECK(Scene.Step().empty());
    CHECK(Scene.GetFocus().SelectedAction == "take"_id);

    gameplay::SetInteractionActionAvailability(Interactable, "take"_id, gameplay::InteractionAvailability::Disabled);
    gameplay::FindInteractionAction(Interactable, "take"_id)->DisabledReason = "prompt.bag_full";
    gameplay::SetInteractionActionAvailability(Interactable, "inspect"_id, gameplay::InteractionAvailability::Hidden);
    CHECK(Scene.Step().empty());
    REQUIRE(Scene.GetFocus().Options.size() == 1u);
    CHECK(Scene.GetFocus().SelectedAvailability == gameplay::InteractionAvailability::Disabled);
    CHECK(Scene.GetFocus().DisabledReason == "prompt.bag_full");

    Scene.PressInteract(1u, "interact"_id);
    CHECK(Scene.Step().empty());
}

TEST_CASE(
    "Two players with their own camera rigs and per-interactor affordance overrides evaluate the world independently",
    "[gameplay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    AffordanceOverrideGameModule Module;
    InteractionScene Scene(core::DefaultFixedTickHz, &Module);
    world::World& WorldRef = Scene.Engine.GetWorld();

    WorldRef.AddOrReplace<gameplay::FirstPersonCameraComponent>(Scene.Camera).FollowPlayerSlot = 1u;
    WorldRef.AddOrReplace<KeyCardComponent>(Scene.Character).HasCard = false;
    WorldRef.AddOrReplace<gameplay::InteractorAffordancesComponent>(Scene.Character);

    auto& DoorActions = WorldRef.Get<gameplay::InteractableComponent>(Scene.Door).Actions;
    DoorActions = {
        gameplay::InteractionActionItem{
            .Action = "unlock"_id,
            .Prompt = "prompt.unlock",
        },
    };

    const world::EntityId CharacterTwo = WorldRef.Spawn("CharacterTwo");
    WorldRef.AddOrReplace<world::TransformComponent>(
        CharacterTwo,
        world::TransformComponent{.Position = core::WorldPosition64{10.0, 0.0, 2.0}}
    );
    WorldRef.AddOrReplace<gameplay::InteractorComponent>(CharacterTwo).ReachM = 3.0f;
    WorldRef.AddOrReplace<KeyCardComponent>(CharacterTwo).HasCard = true;
    WorldRef.AddOrReplace<gameplay::InteractorAffordancesComponent>(CharacterTwo);

    const world::EntityId PlayerTwo = WorldRef.Spawn("PlayerTwo");
    WorldRef.AddOrReplace<gameplay::PlayerComponent>(PlayerTwo) =
        gameplay::PlayerComponent{.Slot = 2, .Controlled = WorldRef.MakeRef(CharacterTwo)};

    const world::EntityId CameraTwo = WorldRef.Spawn("CameraTwo");
    WorldRef.AddOrReplace<world::TransformComponent>(
        CameraTwo,
        world::TransformComponent{.Position = core::WorldPosition64{10.0, 1.6, 2.0}}
    );
    WorldRef.AddOrReplace<world::CameraComponent>(CameraTwo);
    WorldRef.AddOrReplace<gameplay::FirstPersonCameraComponent>(CameraTwo).FollowPlayerSlot = 2u;

    const world::EntityId DoorTwo = WorldRef.Spawn("DoorTwo");
    WorldRef.AddOrReplace<world::TransformComponent>(
        DoorTwo,
        world::TransformComponent{.Position = core::WorldPosition64{10.0, 1.0, 0.0}}
    );
    WorldRef.AddOrReplace<gameplay::InteractableComponent>(DoorTwo) = gameplay::InteractableComponent{
        .Actions = {gameplay::InteractionActionItem{.Action = "unlock"_id, .Prompt = "prompt.unlock"}},
        .MaxDistanceM = 3.0f,
    };
    WorldRef.AddOrReplace<physics::ColliderComponent>(DoorTwo).HalfExtentsM = core::Vec3{0.5f, 1.0f, 0.1f};

    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus(Scene.Character).Focused) == Scene.Door);
    CHECK(Scene.GetFocus(Scene.Character).SelectedAvailability == gameplay::InteractionAvailability::Disabled);
    CHECK(Scene.GetFocus(Scene.Character).DisabledReason == "prompt.card_required");

    CHECK(WorldRef.Resolve(Scene.GetFocus(CharacterTwo).Focused) == DoorTwo);
    CHECK(Scene.GetFocus(CharacterTwo).SelectedAvailability == gameplay::InteractionAvailability::Available);
    CHECK(Scene.GetFocus(CharacterTwo).Prompt == "prompt.swipe_card");

    Scene.PressInteract(1u);
    Scene.PressInteract(2u);
    const std::vector<gameplay::InteractionMessage> Used = Scene.Step();
    REQUIRE(Used.size() == 1u);
    CHECK(WorldRef.Resolve(Used.front().Interactor) == CharacterTwo);
    CHECK(WorldRef.Resolve(Used.front().Target) == DoorTwo);
    CHECK(Used.front().Action == "unlock"_id);
}

TEST_CASE(
    "Proximity discovery filters wall-occluded targets, breaks ties by UUID and keeps focus with hysteresis",
    "[gameplay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<world::CameraComponent>(Scene.Camera).IsActive = false;
    REQUIRE(WorldRef.IsAlive(Scene.Door));
    WorldRef.Despawn(Scene.Door);

    const world::EntityId Sensor = WorldRef.Spawn("ProximitySensor");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Sensor,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.0, 0.0}}
    );
    WorldRef.AddOrReplace<physics::ColliderComponent>(Sensor).HalfExtentsM = core::Vec3{4.0f, 2.0f, 4.0f};
    WorldRef.AddOrReplace<physics::SensorComponent>(Sensor);

    {
        auto Edited = WorldRef.Get<world::TransformComponent>(Scene.Character);
        Edited.Position = core::WorldPosition64{0.0, 0.0, 0.0};
        WorldRef.Set(Scene.Character, Edited);
    }
    auto& Interactor = WorldRef.Get<gameplay::InteractorComponent>(Scene.Character);
    Interactor.ProbeMode = gameplay::InteractionProbeMode::Proximity;
    Interactor.ReachM = 3.5f;
    Interactor.FocusStickinessWeight = 0.25f;
    Interactor.ProximitySensor = WorldRef.MakeRef(Sensor);

    const auto SpawnItem = [&](const char* Name, const core::Uuid& Id, core::WorldPosition64 Position) {
        const world::EntityId Item = WorldRef.SpawnWithUuid(Name, Id);
        WorldRef.AddOrReplace<world::TransformComponent>(Item, world::TransformComponent{.Position = Position});
        WorldRef.AddOrReplace<physics::ColliderComponent>(Item).HalfExtentsM = core::Vec3{0.2f, 0.2f, 0.2f};
        WorldRef.AddOrReplace<physics::RigidBodyComponent>(Item).MotionKind = physics::BodyMotionKind::Kinematic;
        WorldRef.AddOrReplace<gameplay::InteractableComponent>(Item) = gameplay::InteractableComponent{
            .Actions = {gameplay::InteractionActionItem{.Action = "take"_id, .Prompt = "prompt.take"}},
            .MaxDistanceM = 3.5f,
        };
        return Item;
    };

    // BehindWall is closer (1.2m) than ClearA/ClearB (2.0m), but a solid wall stands between Character and BehindWall.
    const world::EntityId Wall = WorldRef.Spawn("Wall");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Wall,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.0, 0.6}}
    );
    WorldRef.AddOrReplace<physics::ColliderComponent>(Wall).HalfExtentsM = core::Vec3{1.5f, 1.5f, 0.1f};

    SpawnItem("BehindWall", core::Uuid{1, 1}, core::WorldPosition64{0.0, 1.0, 1.2});
    const world::EntityId HigherUuidItem =
        SpawnItem("HigherUuid", core::Uuid{9, 0}, core::WorldPosition64{-1.0, 1.0, -1.5});
    const world::EntityId LowerUuidItem =
        SpawnItem("LowerUuid", core::Uuid{2, 0}, core::WorldPosition64{1.0, 1.0, -1.5});

    CHECK(Scene.Step().empty());
    // BehindWall is rejected by line-of-sight; symmetric items break the tie deterministically by lower Uuid.
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == LowerUuidItem);

    // Slight step toward HigherUuidItem stays within FocusStickinessWeight hysteresis, avoiding boundary flicker.
    {
        auto Edited = WorldRef.Get<world::TransformComponent>(Scene.Character);
        Edited.Position = core::WorldPosition64{-0.08, 0.0, 0.0};
        WorldRef.Set(Scene.Character, Edited);
    }
    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == LowerUuidItem);

    {
        auto Edited = WorldRef.Get<world::TransformComponent>(Scene.Character);
        Edited.Position = core::WorldPosition64{-0.85, 0.0, 0.0};
        WorldRef.Set(Scene.Character, Edited);
    }
    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == HigherUuidItem);

    // Clearing ProximitySensor also discovers nearby static interactables within ReachM directly.
    Interactor.ProximitySensor = {};
    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == HigherUuidItem);
}

TEST_CASE("Reach to a mesh collider is measured to the mesh, not to a box around its origin", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    for (const auto Shape : {physics::ColliderShapeKind::ConvexHull, physics::ColliderShapeKind::StaticTriangleMesh}) {
        InteractionScene Scene;
        world::World& WorldRef = Scene.Engine.GetWorld();
        // A capsule mesh lying toward the character: its near end is 2 m from its origin.
        WorldRef.AddOrReplace<world::TransformComponent>(
            Scene.Door,
            world::TransformComponent{
                .Position = core::WorldPosition64{0.0, 1.0, 0.0},
                .Rotation = glm::angleAxis(glm::radians(90.0f), core::Axis::Right),
                .Scale = core::Vec3{2.0f, 2.0f, 2.0f},
            }
        );
        WorldRef.AddOrReplace<physics::ColliderComponent>(Scene.Door) = physics::ColliderComponent{
            .Shape = Shape,
            .MeshAssetPath = core::MeshPath("engine://primitives/capsule"),
        };
        const auto StandAt = [&](f64 Z) {
            WorldRef.AddOrReplace<world::TransformComponent>(
                Scene.Character,
                world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, Z}}
            );
            WorldRef.AddOrReplace<world::TransformComponent>(
                Scene.Camera,
                world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.0, Z + 1.0}}
            );
            Scene.Step();
            Scene.PressInteract();
            return Scene.Step().size();
        };
        INFO("shape " << core::EnumName(Shape));
        CHECK(StandAt(4.5) == 1u);
        CHECK(StandAt(5.5) == 0u);
    }
}

TEST_CASE("An NPC without a camera executes validated actions through InteractRequest", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<world::CameraComponent>(Scene.Camera).IsActive = false;

    const world::EntityId Npc = WorldRef.Spawn("Npc");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Npc,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, 1.5}}
    );
    WorldRef.AddOrReplace<gameplay::InteractorComponent>(Npc) = gameplay::InteractorComponent{
        .ProbeMode = gameplay::InteractionProbeMode::Manual,
        .ReachM = 2.5f,
    };

    auto& DoorInteractable = WorldRef.Get<gameplay::InteractableComponent>(Scene.Door);
    DoorInteractable.Actions = {
        gameplay::InteractionActionItem{.Action = "open"_id, .Prompt = "prompt.open_door"},
        gameplay::InteractionActionItem{
            .Action = "close"_id,
            .Prompt = "prompt.close_door",
            .Availability = gameplay::InteractionAvailability::Hidden,
        },
    };

    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(Npc),
            .Target = WorldRef.MakeRef(Scene.Door),
            .Action = "close"_id,
        }
    );
    CHECK(Scene.Step().empty());

    // Requesting an Available action within reach emits the exact same InteractionMessage as a player, after a pause
    // too.
    Scene.Engine.SetSimulationPaused(true);
    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(Npc),
            .Target = WorldRef.MakeRef(Scene.Door),
            .Action = "open"_id,
        }
    );
    CHECK(Scene.Step().empty());
    Scene.Engine.SetSimulationPaused(false);
    const std::vector<gameplay::InteractionMessage> Used = Scene.Step();
    REQUIRE(Used.size() == 1u);
    CHECK_FALSE(Used.front().Player.IsSet());
    CHECK(WorldRef.Resolve(Used.front().Interactor) == Npc);
    CHECK(WorldRef.Resolve(Used.front().Target) == Scene.Door);
    CHECK(Used.front().Action == "open"_id);
}

TEST_CASE("A requested hold on a player's character runs to its end without a held input", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<gameplay::InteractableComponent>(Scene.Door).Actions = {
        gameplay::InteractionActionItem{
            .Action = "search"_id,
            .Prompt = "prompt.search",
            .DurationSec = 0.1f,
            .InputMode = gameplay::InteractionInputMode::Hold,
        },
    };
    CHECK(Scene.Step().empty());

    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(Scene.Character),
            .Target = WorldRef.MakeRef(Scene.Door),
            .Action = "search"_id,
        }
    );
    std::vector<gameplay::InteractionMessage> Completed;
    for (u32 Tick = 0; Tick < 12u && Completed.empty(); ++Tick) {
        Completed = Scene.Step();
        CHECK(Scene.ReadCanceled().empty());
    }
    REQUIRE(Completed.size() == 1u);
    CHECK(Completed.front().Action == "search"_id);
}

TEST_CASE("A paused hold does not move on to another action when the held one is gone", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<gameplay::InteractorComponent>(Scene.Character).CancelOnPause = false;
    auto& Actions = WorldRef.Get<gameplay::InteractableComponent>(Scene.Door).Actions;
    Actions = {
        gameplay::InteractionActionItem{.Action = "search"_id, .Prompt = "prompt.search", .DurationSec = 0.5f},
        gameplay::InteractionActionItem{
            .Action = "lock"_id,
            .Prompt = "prompt.lock",
            .InputAction = "lock"_id,
            .DurationSec = 0.5f
        },
    };
    CHECK(Scene.Step().empty());
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    REQUIRE(Scene.GetFocus().InProgress);

    Scene.Engine.SetSimulationPaused(true);
    Actions.erase(Actions.begin());
    CHECK(Scene.Step().empty());
    CHECK(Scene.GetFocus().SelectedAction == "search"_id);

    Scene.Engine.SetSimulationPaused(false);
    CHECK(Scene.Step().empty());
    REQUIRE(Scene.ReadCanceled().size() == 1u);
    CHECK(Scene.ReadCanceled().front().Reason == gameplay::InteractionCancelReason::ConditionFailed);
}

TEST_CASE(
    "Sustained Hold and Toggle interactions lock target while looking away, cancel cleanly and match duration across "
    "tick rates",
    "[gameplay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;

    const auto MeasureToggleCompletionTicks = [](u32 TickHz) {
        InteractionScene TimedScene(TickHz);
        world::World& WorldRef = TimedScene.Engine.GetWorld();
        WorldRef.Get<gameplay::InteractorComponent>(TimedScene.Character).ToggleSustainedInteractions = true;
        WorldRef.Get<gameplay::InteractableComponent>(TimedScene.Door).Actions = {
            gameplay::InteractionActionItem{
                .Action = "harvest"_id,
                .Prompt = "prompt.harvest",
                .DurationSec = 0.5f,
                .InputMode = gameplay::InteractionInputMode::Hold,
            },
        };
        CHECK(TimedScene.Step().empty());
        TimedScene.PressInteract();
        u32 Ticks = 0;
        for (u32 StepIndex = 0; StepIndex < 120u; ++StepIndex) {
            ++Ticks;
            const std::vector<gameplay::InteractionMessage> Messages = TimedScene.Step();
            if (!Messages.empty()) {
                REQUIRE(Messages.size() == 1u);
                CHECK(Messages.front().Action == "harvest"_id);
                CHECK(TimedScene.ReadCanceled().empty());
                return Ticks;
            }
        }
        return 0u;
    };

    const u32 TicksAt60Hz = MeasureToggleCompletionTicks(60u);
    const u32 TicksAt30Hz = MeasureToggleCompletionTicks(30u);
    REQUIRE(TicksAt60Hz > 0u);
    REQUIRE(TicksAt30Hz > 0u);
    CHECK(std::abs(static_cast<f64>(TicksAt60Hz) / 60.0 - 0.5) <= 1.0 / 60.0 + 1.0e-6);
    CHECK(std::abs(static_cast<f64>(TicksAt30Hz) / 30.0 - 0.5) <= 1.0 / 30.0 + 1.0e-6);

    InteractionScene ToggleScene(60u);
    world::World& ToggleWorld = ToggleScene.Engine.GetWorld();
    ToggleWorld.Get<gameplay::InteractableComponent>(ToggleScene.Door).Actions = {
        gameplay::InteractionActionItem{
            .Action = "harvest"_id,
            .Prompt = "prompt.harvest",
            .DurationSec = 0.5f,
            .InputMode = gameplay::InteractionInputMode::Toggle,
        },
    };
    CHECK(ToggleScene.Step().empty());
    ToggleScene.PressInteract();
    CHECK(ToggleScene.Step().empty());
    REQUIRE(ToggleScene.GetFocus().InProgress);
    CHECK(ToggleScene.Step().empty());
    REQUIRE(ToggleScene.GetFocus().InProgress);
    ToggleScene.PressInteract();
    CHECK(ToggleScene.Step().empty());
    REQUIRE(ToggleScene.ReadCanceled().size() == 1u);
    CHECK(ToggleScene.ReadCanceled().front().Reason == gameplay::InteractionCancelReason::Canceled);
    CHECK_FALSE(ToggleScene.GetFocus().InProgress);
    CHECK(ToggleWorld.Resolve(ToggleScene.GetFocus().Focused) == ToggleScene.Door);
}

TEST_CASE(
    "A hold interaction cancels on release, keeps its target while looking away and freezes in a pause",
    "[gameplay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene HoldScene(60u);
    world::World& WorldRef = HoldScene.Engine.GetWorld();
    WorldRef.Get<gameplay::InteractableComponent>(HoldScene.Door).Actions = {
        gameplay::InteractionActionItem{
            .Action = "search"_id,
            .Prompt = "prompt.search",
            .DurationSec = 0.1f,
            .InputMode = gameplay::InteractionInputMode::Hold,
        },
    };
    CHECK(HoldScene.Step().empty());

    HoldScene.PressInteract();
    CHECK(HoldScene.Step().empty());
    CHECK(HoldScene.GetFocus().InProgress);
    CHECK(HoldScene.Step().empty());
    REQUIRE(HoldScene.ReadCanceled().size() == 1u);
    CHECK(HoldScene.ReadCanceled().front().Reason == gameplay::InteractionCancelReason::InputReleased);
    CHECK_FALSE(HoldScene.GetFocus().InProgress);

    HoldScene.PressInteract();
    CHECK(HoldScene.Step().empty());
    REQUIRE(HoldScene.GetFocus().InProgress);

    {
        auto Edited = WorldRef.Get<world::TransformComponent>(HoldScene.Camera);
        Edited.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 90.0f, 0.0f});
        WorldRef.Set(HoldScene.Camera, Edited);
    }
    HoldScene.HoldInteract();
    CHECK(HoldScene.Step().empty());
    CHECK(HoldScene.GetFocus().InProgress);
    CHECK(WorldRef.Resolve(HoldScene.GetFocus().Focused) == HoldScene.Door);

    const f32 FrozenElapsedSec = HoldScene.GetFocus().ElapsedSec;
    HoldScene.Engine.SetSimulationPaused(true);
    CHECK(HoldScene.Step().empty());
    CHECK(HoldScene.GetFocus().InProgress);
    CHECK(HoldScene.GetFocus().ElapsedSec == Catch::Approx(FrozenElapsedSec));
    HoldScene.Engine.SetSimulationPaused(false);

    std::vector<gameplay::InteractionMessage> Completed;
    for (u32 Remaining = 0; Remaining < 6u && Completed.empty(); ++Remaining) {
        HoldScene.HoldInteract();
        Completed = HoldScene.Step();
    }
    REQUIRE(Completed.size() == 1u);
    CHECK(Completed.front().Action == "search"_id);
    CHECK(HoldScene.ReadCanceled().empty());
}

TEST_CASE("The lower uuid takes a one-taker action when two ask on the same tick", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<world::CameraComponent>(Scene.Camera).IsActive = false;
    const world::EntityId FirstNpc = SpawnInteractingNpc(WorldRef, "FirstNpc", core::Uuid{1, 10}, -0.5);
    const world::EntityId SecondNpc = SpawnInteractingNpc(WorldRef, "SecondNpc", core::Uuid{1, 20}, 0.5);
    const world::EntityId KeyItem = WorldRef.Spawn("SingleKey");
    WorldRef.AddOrReplace<world::TransformComponent>(
        KeyItem,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.8, 0.5}}
    );
    WorldRef.AddOrReplace<physics::ColliderComponent>(KeyItem).HalfExtentsM = core::Vec3{0.15f, 0.15f, 0.15f};
    WorldRef.AddOrReplace<gameplay::InteractableComponent>(KeyItem) = gameplay::InteractableComponent{
        .Actions = {gameplay::InteractionActionItem{
            .Action = "take"_id,
            .Prompt = "prompt.take_key",
            .OneTakerPerTick = true,
        }},
        .MaxDistanceM = 3.0f,
    };

    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(SecondNpc),
            .Target = WorldRef.MakeRef(KeyItem),
            .Action = "take"_id,
        }
    );
    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(FirstNpc),
            .Target = WorldRef.MakeRef(KeyItem),
            .Action = "take"_id,
        }
    );
    const std::vector<gameplay::InteractionMessage> Taken = Scene.Step();
    REQUIRE(Taken.size() == 1u);
    CHECK(WorldRef.Resolve(Taken.front().Interactor) == FirstNpc);
}

TEST_CASE("A seat is claimed, refuses a rival, is occupied, and is free again once its user is gone", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<world::CameraComponent>(Scene.Camera).IsActive = false;
    const world::EntityId FirstNpc = SpawnInteractingNpc(WorldRef, "FirstNpc", core::Uuid{1, 10}, -0.5);
    const world::EntityId SecondNpc = SpawnInteractingNpc(WorldRef, "SecondNpc", core::Uuid{1, 20}, 0.5);
    const world::EntityId Chair = SpawnChair(
        WorldRef,
        {.Action = "sit"_id, .Prompt = "prompt.sit", .Slot = "seat"_id},
        {.Slot = "seat"_id,
         .LocalOffsetM = core::Vec3{0.0f, 0.0f, 0.4f},
         .LocalYawDeg = core::Degrees{180.0f},
         .HoldAfterComplete = true,
         .BusyReason = "prompt.seat_taken"}
    );

    CHECK(Scene.Step().empty());
    const auto ReadSeat = [&]() -> gameplay::InteractionSlotStateItem {
        const auto* Runtime = std::as_const(WorldRef).TryGet<gameplay::InteractableRuntimeComponent>(Chair);
        REQUIRE(Runtime != nullptr);
        const gameplay::InteractionSlotStateItem* Seat = gameplay::FindInteractionSlotState(*Runtime, "seat"_id);
        REQUIRE(Seat != nullptr);
        return *Seat;
    };
    CHECK(ReadSeat().Phase == gameplay::InteractionSlotPhase::Free);

    const auto& ChairGlobal = WorldRef.Get<world::GlobalTransformComponent>(Chair);
    const gameplay::InteractionSlotItem* SeatDefinition =
        gameplay::FindInteractionSlot(WorldRef.Get<gameplay::InteractableComponent>(Chair), "seat"_id);
    REQUIRE(SeatDefinition != nullptr);
    CHECK(
        gameplay::ResolveInteractionSlotPosition(ChairGlobal, *SeatDefinition)
            .DistanceTo(core::WorldPosition64{0.0, 0.5, 0.9}) < 1.0e-4
    );
    CHECK(
        (gameplay::ResolveInteractionSlotRotation(ChairGlobal, *SeatDefinition) * core::Axis::Forward).z ==
        Catch::Approx(1.0f)
    );

    WorldRef.SendRequest(
        gameplay::InteractionClaimSlotRequest{
            .Interactor = WorldRef.MakeRef(FirstNpc),
            .Target = WorldRef.MakeRef(Chair),
            .Slot = "seat"_id,
        }
    );
    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(SecondNpc),
            .Target = WorldRef.MakeRef(Chair),
            .Action = "sit"_id,
        }
    );
    CHECK(Scene.Step().empty());
    CHECK(ReadSeat().Phase == gameplay::InteractionSlotPhase::Claimed);
    CHECK(WorldRef.Resolve(ReadSeat().User) == FirstNpc);

    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(FirstNpc),
            .Target = WorldRef.MakeRef(Chair),
            .Action = "sit"_id,
        }
    );
    const std::vector<gameplay::InteractionMessage> Sat = Scene.Step();
    REQUIRE(Sat.size() == 1u);
    CHECK(Sat.front().Slot == "seat"_id);
    CHECK(ReadSeat().Phase == gameplay::InteractionSlotPhase::Occupied);

    REQUIRE(WorldRef.IsAlive(FirstNpc));
    WorldRef.Despawn(FirstNpc);
    CHECK(Scene.Step().empty());
    CHECK(ReadSeat().Phase == gameplay::InteractionSlotPhase::Free);

    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(SecondNpc),
            .Target = WorldRef.MakeRef(Chair),
            .Action = "sit"_id,
        }
    );
    REQUIRE(Scene.Step().size() == 1u);
    CHECK(ReadSeat().Phase == gameplay::InteractionSlotPhase::Occupied);
    CHECK(WorldRef.Resolve(ReadSeat().User) == SecondNpc);

    WorldRef.SendRequest(
        gameplay::InteractionReleaseSlotRequest{
            .Interactor = WorldRef.MakeRef(SecondNpc),
            .Target = WorldRef.MakeRef(Chair),
            .Slot = "seat"_id,
        }
    );
    CHECK(Scene.Step().empty());
    CHECK(ReadSeat().Phase == gameplay::InteractionSlotPhase::Free);
}

TEST_CASE("A finished hold takes its slot again when it was released half way", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<world::CameraComponent>(Scene.Camera).IsActive = false;
    const world::EntityId Npc = SpawnInteractingNpc(WorldRef, "Npc", core::Uuid{1, 10}, 0.0);
    const world::EntityId Chair = SpawnChair(
        WorldRef,
        {.Action = "sit"_id, .Prompt = "prompt.sit", .DurationSec = 0.2f, .Slot = "seat"_id},
        {.Slot = "seat"_id, .HoldAfterComplete = true}
    );
    CHECK(Scene.Step().empty());
    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(Npc),
            .Target = WorldRef.MakeRef(Chair),
            .Action = "sit"_id,
        }
    );
    CHECK(Scene.Step().empty());
    WorldRef.SendRequest(
        gameplay::InteractionReleaseSlotRequest{
            .Interactor = WorldRef.MakeRef(Npc),
            .Target = WorldRef.MakeRef(Chair),
            .Slot = "seat"_id,
        }
    );
    usize Completed = 0;
    for (u32 Tick = 0; Tick < 30u; ++Tick) {
        Completed += Scene.Step().size();
    }
    CHECK(Completed == 1u);
    const gameplay::InteractionSlotStateItem& Seat =
        WorldRef.Get<gameplay::InteractableRuntimeComponent>(Chair).Slots.front();
    CHECK(Seat.Phase == gameplay::InteractionSlotPhase::Occupied);
    CHECK(WorldRef.Resolve(Seat.User) == Npc);
}

TEST_CASE("An action without a slot leaves an unnamed slot to its holder", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    WorldRef.Get<world::CameraComponent>(Scene.Camera).IsActive = false;
    const world::EntityId Holder = SpawnInteractingNpc(WorldRef, "Holder", core::Uuid{1, 10}, -0.5);
    const world::EntityId Reader = SpawnInteractingNpc(WorldRef, "Reader", core::Uuid{1, 20}, 0.5);
    const world::EntityId Chair = SpawnChair(WorldRef, {.Action = "read"_id, .Prompt = "prompt.read"}, {});
    CHECK(Scene.Step().empty());
    WorldRef.SendRequest(
        gameplay::InteractionClaimSlotRequest{
            .Interactor = WorldRef.MakeRef(Holder),
            .Target = WorldRef.MakeRef(Chair),
        }
    );
    CHECK(Scene.Step().empty());
    WorldRef.SendRequest(
        gameplay::InteractRequest{
            .Interactor = WorldRef.MakeRef(Reader),
            .Target = WorldRef.MakeRef(Chair),
            .Action = "read"_id,
        }
    );
    CHECK(Scene.Step().size() == 1u);
    const gameplay::InteractionSlotStateItem& Slot =
        WorldRef.Get<gameplay::InteractableRuntimeComponent>(Chair).Slots.front();
    CHECK(Slot.Phase == gameplay::InteractionSlotPhase::Claimed);
    CHECK(WorldRef.Resolve(Slot.User) == Holder);
}

TEST_CASE("A claim on something without that slot says why it is dropped", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();
    const world::EntityId Npc = SpawnInteractingNpc(WorldRef, "Npc", core::Uuid{1, 10}, 0.5);
    const world::EntityId Chair = SpawnChair(WorldRef, {.Action = "sit"_id, .Prompt = "sit"}, {.Slot = "seat"_id});
    const world::EntityId Rock = WorldRef.Spawn("Rock");
    test::RecordedLog Log(core::LogCategory::Gameplay);
    const auto Claim = [&](world::EntityId Target, core::StringId Slot) {
        WorldRef.SendRequest(
            gameplay::InteractionClaimSlotRequest{
                .Interactor = WorldRef.MakeRef(Npc),
                .Target = WorldRef.MakeRef(Target),
                .Slot = Slot,
            }
        );
        CHECK(Scene.Step().empty());
    };
    Claim(Chair, "seat"_id);
    CHECK_FALSE(Log.Logged("InteractionClaimSlotRequest", ""));
    Claim(Chair, "saet"_id);
    CHECK(Log.Logged("InteractionClaimSlotRequest", "'saet'"));
    Claim(Rock, "seat"_id);
    CHECK(Log.Logged("InteractionClaimSlotRequest", WorldRef.GetUuid(Rock).ToString()));
}
