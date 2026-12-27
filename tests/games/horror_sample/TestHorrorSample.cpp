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
    "Horror Sample: the HUD shows the focused prompt over its object, a read memo while it is looked at, and the keys "
    "carried",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    using games::horror_sample::HorrorHudResource;
    SampleSession Session{MakeSampleConfig()};
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const auto Hud = [&]() -> const HorrorHudResource& {
        const auto* Found = World.TryGetResource<HorrorHudResource>();
        REQUIRE(Found != nullptr);
        return *Found;
    };
    const world::EntityId Memo = World.FindEntityByName("FrontDeskMemoItem");
    REQUIRE(Memo.IsValid());
    StartRound(Session);
    CHECK_FALSE(Hud().PromptShown);
    CHECK(Hud().Keys.empty());

    REQUIRE(RunTo(Session, 3.0, 7.4));
    const core::WorldPosition64 Eye = CameraView(World).Position;
    Session.Step(
        1,
        LookToward(
            World,
            core::Vec3{static_cast<f32>(3.0 - Eye.X), static_cast<f32>(0.83 - Eye.Y), static_cast<f32>(8.5 - Eye.Z)}
        )
    );
    Session.Step(1);
    CHECK(Hud().PromptShown);
    CHECK(Hud().Prompt == "prompt.read_memo");
    CHECK(Hud().PromptPosition.DistanceTo(core::WorldPosition64{3.0, 0.83, 8.5}) < 0.1);
    CHECK_FALSE(Hud().MemoShown);

    PressInteract(Session);
    CHECK(Hud().MemoShown);
    CHECK(Hud().MemoText == "memo.front_desk_note");
    CHECK_FALSE(Hud().PromptShown);

    Session.Step(1, LookToward(World, core::Vec3{0.0f, 0.0f, -1.0f}));
    Session.Step(1);
    CHECK_FALSE(Hud().MemoShown);

    const world::EntityId Character = FindPlayerCharacter(World);
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, World.FindEntityByName("OfficeKeyItem")));
    PressInteract(Session);
    CHECK(Hud().Keys == std::vector<std::string>{"item.office_key"});
}

TEST_CASE(
    "Horror Sample: the title, HUD, caught and escaped screens open with their states, and the ending goes back to the "
    "title",
    "[horror_sample][game_project][ui]"
) {
    using namespace plana;
    using games::horror_sample::HorrorState;
    const test::ScopedConsoleSilence ConsoleSilence;
    games::horror_sample::HorrorSampleModule Module;
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-horror-screens", "game://scenes/horror_sample.scene.json", 640, 360);
    Config.WorkerThreads = 2;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the Horror Sample screen test");
    }
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(2) == 2u);
    REQUIRE(Engine.TryGetUi() != nullptr);
    world::World& UiEntities = Engine.TryGetUi()->GetWorld();
    const auto ShownText = [&](const char* Name) {
        const auto* Text = UiEntities.TryGet<ui::TextRuntimeComponent>(UiEntities.FindEntityByName(Name));
        REQUIRE(Text != nullptr);
        return Text->String;
    };
    const auto ShownImage = [&](const char* Name) {
        const auto* Image = UiEntities.TryGet<ui::ImageNodeComponent>(UiEntities.FindEntityByName(Name));
        REQUIRE(Image != nullptr);
        return Image->Image;
    };
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/title.ui.json"});
    CHECK(ShownText("title_heading") == "불 꺼진 호텔");
    CHECK(ShownText("howto_heading") == "조작법");
    CHECK(ShownText("title_hint_start") == "시작");
    CHECK(ShownImage("title_hint_start_key") == "engine://ui/input_prompts/keyboard/e.png");
    CHECK(ShownImage("title_hint_settings_key") == "engine://ui/input_prompts/keyboard/escape.png");

    const auto Enter = [&](HorrorState State) {
        Engine.GetWorld().SendRequest(gameplay::ChangeGameState(State));
        REQUIRE(Engine.StepFrames(2) == 2u);
    };
    Enter(HorrorState::Playing);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/hud.ui.json"});
    CHECK(ShownText("keys_heading") == "가진 것");
    const auto* Prompt = UiEntities.TryGet<ui::NodeRuntimeComponent>(UiEntities.FindEntityByName("prompt"));
    REQUIRE(Prompt != nullptr);
    CHECK_FALSE(Prompt->Shown);

    Enter(HorrorState::Caught);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/caught.ui.json"});
    CHECK(ShownText("caught_heading") == "잡혔습니다");
    Enter(HorrorState::Escaped);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/escaped.ui.json"});
    CHECK(ShownText("ending_skip_text") == "건너뛰기");
    CHECK(ShownImage("ending_skip_key") == "engine://ui/input_prompts/keyboard/backspace.png");

    // The ending video's end (or Esc) sends horror.ending_done, which loads the scene again at the title.
    Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "horror.ending_done"_id});
    REQUIRE(Engine.StepFrames(4) == 4u);
    const auto* State = std::as_const(Engine.GetWorld()).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    CHECK(State->IsIn(HorrorState::Title));
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/title.ui.json"});

    // A new level made in the Editor while this game is loaded.
    Engine.GetWorld().SendRequest(gameplay::ChangeGameState(HorrorState::Playing));
    REQUIRE(Engine.StepFrame());
    Engine.ClearWorldScene("empty");
    CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
    REQUIRE(Engine.StepFrames(4) == 4u);
    CHECK(State->Current.IsEmpty());
    CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
    Engine.Shutdown();
}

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
