#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "GameSession.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#if defined(PLANA_BUILD_EDITOR)
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/editor/EditorApp.h"
#endif
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using SampleSession = plana::test::GameSession<plana::games::first_person_sample::FirstPersonSampleModule>;

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig() {
    return plana::test::MakeGameSessionConfig(
        "plana-first-person-sample",
        "game://scenes/first_person_sample.scene.json"
    );
}

[[nodiscard]] plana::core::Json BuildFireInputs(plana::i32 Frames) {
    plana::core::Json Inputs = plana::core::Json::MakeArray();
    for (plana::i32 Frame = 0; Frame < Frames; ++Frame) {
        Inputs.PushBack(
            Frame % 2 == 0 ? plana::core::Json{{"Actions", {"primary_action"}}} : plana::core::Json::MakeObject()
        );
    }
    return Inputs;
}

[[nodiscard]] std::vector<std::pair<plana::world::EntityId, plana::core::WorldPosition64>> CaptureCrates(
    plana::world::World& World
) {
    std::vector<std::pair<plana::world::EntityId, plana::core::WorldPosition64>> Crates;
    World.Each<plana::world::NameComponent, plana::world::TransformComponent>(
        [&Crates](
            plana::world::EntityId Entity,
            const plana::world::NameComponent& Name,
            const plana::world::TransformComponent& Transform
        ) {
            if (Name.Name.starts_with("Crate")) {
                Crates.emplace_back(Entity, Transform.Position);
            }
        }
    );
    return Crates;
}

[[nodiscard]] plana::core::Json GameState(SampleSession& Session) {
    using plana::core::Json;
    Json Launchers = Json::MakeArray();
    const Json LauncherEntities = Session.Call("world_query", {{"WithComponents", {"ProjectileLauncher"}}})["Entities"];
    for (const Json& Entity : LauncherEntities.Elements()) {
        const Json& Launcher = Entity["Components"]["ProjectileLauncher"];
        Launchers.PushBack({
            {"Name", Entity["Name"]},
            {"Enabled", Launcher["Enabled"]},
            {"ShotsFired", Launcher["ShotsFired"]},
            {"CooldownRemainingSec", Launcher["CooldownRemainingSec"]},
        });
    }
    Json Projectiles = Json::MakeArray();
    const Json ProjectileEntities =
        Session.Call("world_query", {{"WithComponents", {"Projectile", "Transform"}}})["Entities"];
    for (const Json& Entity : ProjectileEntities.Elements()) {
        const Json& Projectile = Entity["Components"]["Projectile"];
        if (Projectile["RemainingLifetimeSec"].AsF64().value_or(std::numeric_limits<plana::f64>::infinity()) <= 0.0) {
            continue;
        }
        Projectiles.PushBack({
            {"Name", Entity["Name"]},
            {"Launcher", Projectile["Launcher"].StringOr("Name")},
            {"Position", Entity["Components"]["Transform"]["Position"]},
            {"RemainingLifetimeSec", Projectile["RemainingLifetimeSec"]},
            {"FirstHit", Projectile["FirstHit"].StringOr("Name")},
        });
    }
    return Json{{"Launchers", std::move(Launchers)}, {"Projectiles", std::move(Projectiles)}};
}

}  // namespace

TEST_CASE(
    "First Person Sample: the crosshair image is cooked with the game",
    "[first_person_sample][game_project][ui]"
) {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    games::first_person_sample::FirstPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(), &Module));
    asset::AssetManager& Assets = Engine.GetAssetManager();
    const asset::TextureLease Crosshair = Assets.LoadTextureSync("game://ui/crosshair.png");
    const asset::TextureAssetPtr Image = Assets.TryGetTexture(Crosshair.Get());
    REQUIRE(Image != nullptr);
    CHECK(Image->Header.Width == 64u);
    CHECK(Image->Header.Height == 64u);
    Engine.Shutdown();
}

#if defined(PLANA_BUILD_EDITOR)
TEST_CASE(
    "First Person Sample: the crosshair follows the game camera through step, play, pause and stop",
    "[first_person_sample][editor][ui]"
) {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    constexpr std::string_view ScenePath = "game://scenes/first_person_sample.scene.json";
    games::first_person_sample::FirstPersonSampleModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-first-person-editor-ui", ScenePath, 960, 540);
    Config.WorkerThreads = 2;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping First Person Sample Editor UI test");
    }

    agent::EditorCommandRegistry Commands(Engine);
    editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands, editor::EditorConfig{.StartPaused = true}));

    const auto HasScheduledPass = [&Engine](std::string_view PassName) {
        const core::Json Inspected = Engine.TryGetRenderer()->Inspect();
        for (const core::Json& Pass : Inspected["RenderGraph"]["ScheduledPasses"].Elements()) {
            if (Pass["Name"] == PassName) {
                return true;
            }
        }
        return false;
    };
    const std::vector<std::string> CrosshairOnly{"game://ui/crosshair.ui.json"};

    const auto CheckView = [&](editor::EditorPlayState Expected) {
        CHECK(Session.GetPlayState() == Expected);
        const bool Editing = Expected == editor::EditorPlayState::Editing;
        CHECK(Engine.GetViewerCameraInfo().Enabled == Editing);
        if (Editing) {
            CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
        } else {
            CHECK(Engine.TryGetUi()->GetOpenScreens() == CrosshairOnly);
        }
        CHECK(HasScheduledPass("GameUi2DPass") == !Editing);
    };

    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Editing);
    CHECK(HasScheduledPass("Overlay2DPass"));

    // Stepping a tick (F9) enters the paused game view.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::F9);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Paused);

    // Play (F8) shows the runtime crosshair in the 3D viewport.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::F8);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Playing);

    // The playing game has the input, so Shift+F8 pauses; the game view keeps its crosshair.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::F8, {platform::KeyCode::LeftShift});
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Paused);

    // Stop (Shift+Escape) reopens the scene in Editing with all runtime UI closed.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::Escape, {platform::KeyCode::LeftShift});
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Editing);

    Session.Shutdown();
    Engine.Shutdown();
}
#endif
