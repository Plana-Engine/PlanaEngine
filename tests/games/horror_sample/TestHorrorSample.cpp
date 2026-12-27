#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "GameSession.h"
#include "RendererGpuTypes.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPlayerJoin.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/horror_sample/Chaser.h"
#include "plana/games/horror_sample/Checkpoints.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Drawers.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Hiding.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/horror_sample/Hud.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Memos.h"
#include "plana/games/horror_sample/Noises.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace {

using plana::games::horror_sample::DoorComponent;
using plana::games::horror_sample::KeyRingComponent;

using SampleSession = plana::test::GameSession<plana::games::horror_sample::HorrorSampleModule>;

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(const std::filesystem::path& SaveDirectory = {}) {
    plana::runtime::RuntimeConfig Config =
        plana::test::MakeGameSessionConfig("plana-horror-sample", "game://scenes/horror_sample.scene.json");
    Config.SaveDirectory = SaveDirectory.string();
    return Config;
}

void StartRound(SampleSession& Session) {
    Session.Step(1, {{"Actions", {"interact"}}});
    Session.Step(1);
}

[[nodiscard]] plana::core::Json GameStateName(SampleSession& Session) {
    return Session.Call("engine_state", {{"Subsystem", "game"}})["GameState"];
}

// Everything the tests compare about a round. Too slow for every frame.
[[nodiscard]] plana::core::Json GameState(SampleSession& Session) {
    using plana::core::Json;
    const auto Entities = [&Session](const char* Component) {
        return Session.Call("world_query", {{"WithComponents", Json::MakeArray({Component})}})["Entities"];
    };
    Json Chasers = Json::MakeArray();
    const Json ChaserEntities = Entities("Chaser");
    for (const Json& Entity : ChaserEntities.Elements()) {
        Chasers.PushBack(
            {{"Name", Entity["Name"]}, {"Controlled", Entity["Components"]["AiController"]["Controlled"]}}
        );
    }
    Json Rings = Json::MakeArray();
    const Json RingEntities = Entities("KeyRing");
    for (const Json& Entity : RingEntities.Elements()) {
        Rings.PushBack({{"Name", Entity["Name"]}, {"Keys", Entity["Components"]["KeyRing"]["Keys"]}});
    }
    Json Doors = Json::MakeArray();
    const Json DoorEntities = Entities("Door");
    for (const Json& Entity : DoorEntities.Elements()) {
        const Json& Door = Entity["Components"]["Door"];
        Doors.PushBack({
            {"Name", Entity["Name"]},
            {"RequiredKey", Door["RequiredKey"]},
            {"Unlocked", Door["Unlocked"]},
            {"Open", Door["Open"]},
        });
    }
    Json Pickups = Json::MakeArray();
    const Json PickupEntities = Entities("KeyPickup");
    for (const Json& Entity : PickupEntities.Elements()) {
        Pickups.PushBack({{"Name", Entity["Name"]}, {"Key", Entity["Components"]["KeyPickup"]["Key"]}});
    }
    return Json{
        {"State", GameStateName(Session)},
        {"Chasers", std::move(Chasers)},
        {"KeyRings", std::move(Rings)},
        {"Doors", std::move(Doors)},
        {"KeyPickups", std::move(Pickups)},
    };
}

[[nodiscard]] std::string NameOf(const plana::world::World& World, plana::world::EntityId Entity) {
    if (!Entity.IsValid() || !World.IsAlive(Entity)) {
        return {};
    }
    const auto* Name = World.TryGet<plana::world::NameComponent>(Entity);
    return Name != nullptr ? Name->Name : std::string{};
}

[[nodiscard]] const plana::core::Json* FindByName(const plana::core::Json& List, const std::string& Name) {
    for (const plana::core::Json& Item : List.Elements()) {
        if (Item["Name"] == Name) {
            return &Item;
        }
    }
    return nullptr;
}

[[nodiscard]] plana::world::EntityId FindPlayerCharacter(plana::world::World& World) {
    plana::world::EntityId Character{};
    World.Each<plana::gameplay::PlayerComponent>([&](plana::world::EntityId /*Entity*/,
                                                     const plana::gameplay::PlayerComponent& Player) {
        Character = World.Resolve(Player.Controlled);
    });
    return Character;
}

[[nodiscard]] bool StandAndAimAt(
    SampleSession& Session,
    plana::world::EntityId Character,
    plana::f64 X,
    plana::f64 Z,
    plana::world::EntityId Target
) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {X, 0.0, Z}});
    f32 SensitivityDegPerUnit = 0.0f;
    World.Each<gameplay::FirstPersonCameraComponent>([&](world::EntityId /*Entity*/,
                                                         const gameplay::FirstPersonCameraComponent& Rig) {
        SensitivityDegPerUnit = Rig.LookSensitivityDegPerUnit;
    });
    REQUIRE(SensitivityDegPerUnit > 0.0f);
    Session.Step(1, {{"LookDelta", {0.0, -200.0 / SensitivityDegPerUnit}}});
    Session.Step(1);
    for (i32 Degree = 0; Degree < 180; ++Degree) {
        const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(Character);
        REQUIRE(Focus != nullptr);
        if (World.Resolve(Focus->Focused) == Target) {
            return true;
        }
        Session.Step(1, {{"LookDelta", {0.0, 1.0 / SensitivityDegPerUnit}}});
    }
    return false;
}

[[nodiscard]] bool CutsceneRunning(plana::world::World& World) {
    bool Running = false;
    World.Each<plana::world::SequencePlayerRuntimeComponent>(
        [&](plana::world::EntityId /*Entity*/, const plana::world::SequencePlayerRuntimeComponent& Player) {
            Running = Running || Player.IsRunning();
        }
    );
    return Running;
}

// Presses interact and waits a second, and for a cutscene it started (the chaser's reveal) to end.
void PressInteract(SampleSession& Session) {
    Session.Step(1, {{"Actions", {"interact"}}});
    Session.Step(60);
    for (plana::i32 Second = 0; Second < 10 && CutsceneRunning(Session.Engine.GetWorld()); ++Second) {
        Session.Step(60);
    }
}

[[nodiscard]] std::vector<std::string> SoundsPlaying(SampleSession& Session) {
    std::vector<std::string> Names;
    const plana::core::Json Inspected = Session.Engine.GetAudioEngine().Inspect();
    for (const plana::core::Json& Stream : Inspected["Streams"].Elements()) {
        if (Stream["Playing"] != true) {
            continue;  // Opened ahead and paused, such as a cutscene's sound before the cutscene plays.
        }
        const std::string* Name = Stream["Name"].AsString();
        Names.push_back(Name != nullptr ? *Name : std::string{});
    }
    return Names;
}

[[nodiscard]] const plana::world::GlobalTransformComponent& CameraView(plana::world::World& World) {
    const plana::world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    const auto* View = World.TryGet<plana::world::GlobalTransformComponent>(Camera);
    REQUIRE(View != nullptr);
    return *View;
}

[[nodiscard]] plana::f32 LookUnitsPerDeg(plana::world::World& World) {
    plana::f32 SensitivityDegPerUnit = 0.0f;
    World.Each<plana::gameplay::FirstPersonCameraComponent>(
        [&](plana::world::EntityId /*Entity*/, const plana::gameplay::FirstPersonCameraComponent& Rig) {
            SensitivityDegPerUnit = Rig.LookSensitivityDegPerUnit;
        }
    );
    REQUIRE(SensitivityDegPerUnit > 0.0f);
    return 1.0f / SensitivityDegPerUnit;
}

[[nodiscard]] plana::core::Json LookToward(plana::world::World& World, const plana::core::Vec3& Direction) {
    using namespace plana;
    const core::Vec3 Forward = CameraView(World).GetForward();
    const core::Vec3 Wanted = glm::normalize(Direction);
    const f32 TurnDeg =
        core::ToDegrees(core::WrapSigned(core::Radians{core::YawRadOf(Wanted) - core::YawRadOf(Forward)})).Value;
    const f32 DownDeg = core::ToDegrees(core::Radians{std::asin(-Wanted.y) - std::asin(-Forward.y)}).Value;
    const f32 Units = LookUnitsPerDeg(World);
    return core::Json{{"LookDelta", {-TurnDeg * Units, DownDeg * Units}}};
}

[[nodiscard]] bool RunTo(SampleSession& Session, plana::f64 X, plana::f64 Z) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    for (i32 Leg = 0; Leg < 200; ++Leg) {
        const auto* State = World.TryGetResource<gameplay::GameStateResource>();
        if (State == nullptr || !State->IsIn(games::horror_sample::HorrorState::Playing)) {
            return false;
        }
        const core::WorldPosition64 At = World.Get<world::TransformComponent>(Character).Position;
        const core::Vec3 Toward{static_cast<f32>(X - At.X), 0.0f, static_cast<f32>(Z - At.Z)};
        const f32 DistanceM = glm::length(Toward);
        if (DistanceM < 0.3f) {
            Session.Step(10);  // Come to a stop.
            return true;
        }
        Session.Step(1, LookToward(World, Toward));
        const i32 Frames = std::clamp(static_cast<i32>(DistanceM / 4.5f * 60.0f), 1, 8);
        Session.Step(Frames, {{"Keys", {"KeyW", "LeftShift"}}});
    }
    return false;
}

[[nodiscard]] bool UseAt(
    SampleSession& Session,
    plana::world::EntityId Target,
    plana::f64 X,
    plana::f64 Y,
    plana::f64 Z
) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    const core::WorldPosition64 Eye = CameraView(World).Position;
    Session.Step(
        1,
        LookToward(
            World,
            core::Vec3{static_cast<f32>(X - Eye.X), static_cast<f32>(Y - Eye.Y), static_cast<f32>(Z - Eye.Z)}
        )
    );
    Session.Step(1);
    const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(FindPlayerCharacter(World));
    if (Focus == nullptr || World.Resolve(Focus->Focused) != Target) {
        return false;
    }
    PressInteract(Session);
    return true;
}

}  // namespace

TEST_CASE(
    "Horror Sample: the dark lobby under the flashlight matches its golden image",
    "[horror_sample][game_project][golden]"
) {
    using namespace plana;
    using games::horror_sample::HorrorState;
    const test::ScopedConsoleSilence ConsoleSilence;
    games::horror_sample::HorrorSampleModule Module;
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-horror-golden", "game://scenes/horror_sample.scene.json", 320, 240);
    Config.WorkerThreads = 2;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the Horror Sample golden image");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    World.SendRequest(gameplay::ChangeGameState(HorrorState::Playing));
    REQUIRE(Engine.StepFrames(2) == 2u);
    const world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    REQUIRE(Camera.IsValid());
    World.SendRequest(
        gameplay::CameraAimRequest{
            .Camera = World.MakeRef(Camera),
            .YawDeg = core::Degrees{-80.0f},
            .PitchDeg = core::Degrees{-15.0f},
        }
    );
    REQUIRE(Engine.StepFrames(30) == 30u);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    test::CheckGoldenImage(
        "horror_lobby_flashlight_320x240.png",
        Captured,
        TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer
    );
    const rhi::ValidationStats Validation = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    Engine.Shutdown();
}
