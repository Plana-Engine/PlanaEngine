#include <catch2/catch_test_macros.hpp>

#include "RendererGpuTypes.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameState.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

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
