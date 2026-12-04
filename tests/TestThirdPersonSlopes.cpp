// Third Person Sample slope station (scripts/build_third_person_sample_scene.py, build_slope_station): the player
// walks up each slope, and foot placement IK puts both feet on the sloped ground (ankle height and toe tilt).

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>

#include "TestGpu.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Log.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/CameraRigSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

// Must match the slope station constants in scripts/build_third_person_sample_scene.py.
constexpr std::array<f32, 3> SlopeAnglesDeg = {10.0f, 20.0f, 30.0f};
constexpr f64 SlopeWidthM = 3.0;
constexpr f64 SlopeFirstXM = 12.0;
constexpr f64 SlopeTopM = 1.5;
constexpr f64 SlopeTopZM = 12.0;

[[nodiscard]] f64 SlopeTangent(usize SlopeIndex) {
    return std::tan(glm::radians(static_cast<f64>(SlopeAnglesDeg[SlopeIndex])));
}

[[nodiscard]] f64 SlopeCenterXM(usize SlopeIndex) {
    return SlopeFirstXM + SlopeWidthM * static_cast<f64>(SlopeIndex);
}

[[nodiscard]] f64 SlopeStartZM(usize SlopeIndex) {
    return SlopeTopZM - SlopeTopM / SlopeTangent(SlopeIndex);
}

// Height of the station's walkable surface at (X, Z): a slope rising toward +Z, then the platform; 0 elsewhere.
[[nodiscard]] f64 SurfaceHeightM(f64 X, f64 Z) {
    for (usize SlopeIndex = 0; SlopeIndex < SlopeAnglesDeg.size(); ++SlopeIndex) {
        if (std::abs(X - SlopeCenterXM(SlopeIndex)) <= SlopeWidthM * 0.5) {
            return std::clamp((Z - SlopeStartZM(SlopeIndex)) * SlopeTangent(SlopeIndex), 0.0, SlopeTopM);
        }
    }
    return 0.0;
}

[[nodiscard]] runtime::RuntimeConfig MakeSlopeConfig(gameplay::IGameModule& Module, bool WithGraphics) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-third-person-slopes";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = WithGraphics ? runtime::GraphicsMode::Enabled : runtime::GraphicsMode::Disabled;
    Config.EnableGpuValidation = WithGraphics;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    Config.Window.Width = 960;
    Config.Window.Height = 540;
    return Config;
}

// One running sample with the player, moved like game code moves it (Transform and physics character together).
class SlopeSession final {
public:
    explicit SlopeSession(bool WithGraphics) {
        PreviousConsole = core::Logger::IsConsoleEnabled();
        core::Logger::SetConsoleEnabled(false);
        Initialized = Engine.Initialize(MakeSlopeConfig(Module, WithGraphics));
        if (Initialized) {
            Dispatcher.emplace(Engine);
            Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
        }
    }
    ~SlopeSession() {
        Dispatcher.reset();
        Engine.Shutdown();
        core::Logger::SetConsoleEnabled(PreviousConsole);
    }
    SlopeSession(const SlopeSession&) = delete;
    SlopeSession& operator=(const SlopeSession&) = delete;

    // Places the player on the surface at (X, Z), facing YawDeg (0 = +Z, uphill on every slope).
    void PlacePlayer(f64 X, f64 Z, f32 YawDeg) {
        const core::Quat Facing = glm::angleAxis(glm::radians(YawDeg), core::Vec3{0.0f, 1.0f, 0.0f});
        const core::WorldPosition64 Position{X, SurfaceHeightM(X, Z) + 0.05, Z};
        auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(Player);
        REQUIRE(Transform != nullptr);
        Transform->Position = Position;
        Transform->Rotation = Facing;
        Engine.GetPhysics().TeleportCharacter(Player, Position, Facing);
    }

    nlohmann::json Step(int Frames, nlohmann::json Inputs = nlohmann::json::array()) {
        nlohmann::json Params = {{"frames", Frames}};
        if (!Inputs.empty()) {
            Params["inputs"] = std::move(Inputs);
        }
        if (!Dispatcher.has_value()) {
            return nlohmann::json::object();
        }
        return Dispatcher->ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "sim.step"},
            {"params", std::move(Params)},
        });
    }

    // World position of a humanoid bone after animation and IK, or nothing when the avatar does not map it.
    [[nodiscard]] std::optional<core::WorldPosition64> BoneWorldPosition(asset::HumanoidBoneId Bone) const {
        const asset::HumanoidAvatarData* Avatar = Engine.GetAnimation().FindEntityAvatar(Player);
        const auto ModelMatrices = Engine.GetAnimation().FindModelSpaceMatrices(Player);
        const auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(Player);
        if (Avatar == nullptr || Transform == nullptr) {
            return std::nullopt;
        }
        const i32 JointIndex = Avatar->FindJointIndex(Bone);
        if (JointIndex < 0 || static_cast<usize>(JointIndex) >= ModelMatrices.size()) {
            return std::nullopt;
        }
        const core::Vec3 ModelPosition{ModelMatrices[static_cast<usize>(JointIndex)][3]};
        return Transform->Position.Translated(Transform->Rotation * (ModelPosition * Transform->Scale));
    }

    // Height of a bone above the station surface right under it.
    [[nodiscard]] std::optional<f64> BoneHeightAboveSurfaceM(asset::HumanoidBoneId Bone) const {
        const std::optional<core::WorldPosition64> Position = BoneWorldPosition(Bone);
        if (!Position.has_value()) {
            return std::nullopt;
        }
        return Position->Y - SurfaceHeightM(Position->X, Position->Z);
    }

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    world::EntityId Player{};
    bool Initialized = false;

private:
    bool PreviousConsole = false;
    std::optional<agent::AgentDispatcher> Dispatcher;
};

[[nodiscard]] nlohmann::json ForwardInputs(int Frames) {
    nlohmann::json Inputs = nlohmann::json::array();
    for (int Frame = 0; Frame < Frames; ++Frame) {
        Inputs.push_back({{"move_axis", {0.0f, 1.0f}}});
    }
    return Inputs;
}

// Checks one foot of the player standing still on a slope: ankle just above the ground, toes not inside it.
void CheckFootOnSlope(const SlopeSession& Session, asset::HumanoidBoneId Foot, asset::HumanoidBoneId Toes) {
    const std::optional<f64> AnkleHeightM = Session.BoneHeightAboveSurfaceM(Foot);
    if (!AnkleHeightM.has_value()) {
        FAIL("the avatar maps no foot bone");
        return;
    }
    INFO("ankle height above the slope " << *AnkleHeightM << " m");
    CHECK(*AnkleHeightM > -0.02);
    CHECK(*AnkleHeightM < 0.18);
    // Without the ankle turned to the slope normal, the toes of the uphill foot would sink into a 30 degree slope.
    if (const std::optional<f64> ToesHeightM = Session.BoneHeightAboveSurfaceM(Toes); ToesHeightM.has_value()) {
        INFO("toes height above the slope " << *ToesHeightM << " m");
        CHECK(*ToesHeightM > -0.03);
        CHECK(*ToesHeightM < 0.15);
    }
}

}  // namespace

TEST_CASE(
    "Third Person Sample: the player walks up every slope of the slope station",
    "[game_project][third_person_sample]"
) {
    SlopeSession Session(false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Player.IsValid());
    REQUIRE(Session.Step(10).contains("result"));

    for (usize SlopeIndex = 0; SlopeIndex < SlopeAnglesDeg.size(); ++SlopeIndex) {
        INFO("slope " << SlopeAnglesDeg[SlopeIndex] << " degrees");
        const f64 X = SlopeCenterXM(SlopeIndex);
        Session.PlacePlayer(X, SlopeStartZM(SlopeIndex) - 1.0, 0.0f);
        REQUIRE(Session.Step(20).contains("result"));

        // Walk forward (+Z with the yaw-0 camera) until the player reaches the platform, at most 12 s.
        const auto* Transform = Session.Engine.GetWorld().TryGet<world::TransformComponent>(Session.Player);
        REQUIRE(Transform != nullptr);
        bool FootIkSeenOnSlope = false;
        for (int Chunk = 0; Chunk < 48 && Transform->Position.Z < SlopeTopZM + 1.0; ++Chunk) {
            REQUIRE(Session.Step(15, ForwardInputs(15)).contains("result"));
            const auto* Foot = Session.Engine.GetWorld().TryGet<anim::FootPlacementComponent>(Session.Player);
            REQUIRE(Foot != nullptr);
            const bool OnSlope = Transform->Position.Y > 0.2 && Transform->Position.Z < SlopeTopZM - 0.5;
            FootIkSeenOnSlope = FootIkSeenOnSlope || (OnSlope && Foot->Active && Foot->Weight > 0.4f);
        }
        INFO("player at " << Transform->Position.X << ", " << Transform->Position.Y << ", " << Transform->Position.Z);
        CHECK(Transform->Position.Z >= SlopeTopZM + 1.0);
        CHECK(Transform->Position.Y > SlopeTopM - 0.1);
        CHECK(FootIkSeenOnSlope);
    }
}

TEST_CASE(
    "Third Person Sample: foot placement IK puts both feet on each slope",
    "[game_project][third_person_sample][ik]"
) {
    SlopeSession Session(false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Step(10).contains("result"));

    for (usize SlopeIndex = 0; SlopeIndex < SlopeAnglesDeg.size(); ++SlopeIndex) {
        const f32 AngleDeg = SlopeAnglesDeg[SlopeIndex];
        INFO("slope " << AngleDeg << " degrees, standing uphill");
        const f64 MiddleZ = (SlopeStartZM(SlopeIndex) + SlopeTopZM) * 0.5;
        Session.PlacePlayer(SlopeCenterXM(SlopeIndex), MiddleZ, 0.0f);
        REQUIRE(Session.Step(45).contains("result"));

        const auto* Character = Session.Engine.GetWorld().TryGet<physics::CharacterControllerComponent>(Session.Player);
        const auto* Foot = Session.Engine.GetWorld().TryGet<anim::FootPlacementComponent>(Session.Player);
        REQUIRE(Character != nullptr);
        REQUIRE(Foot != nullptr);
        CHECK(Character->IsGrounded);
        CHECK(Foot->Active);
        CHECK(Foot->Weight > 0.7f);
        // The ground normal handed to the ankle tilts by the slope angle.
        const f32 ExpectedNormalY = std::cos(glm::radians(AngleDeg));
        CHECK(std::abs(Foot->LeftFootNormalModel.y - ExpectedNormalY) < 0.02f);
        CHECK(std::abs(Foot->RightFootNormalModel.y - ExpectedNormalY) < 0.02f);
        CheckFootOnSlope(Session, asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::LeftToes);
        CheckFootOnSlope(Session, asset::HumanoidBoneId::RightFoot, asset::HumanoidBoneId::RightToes);
    }

    // Standing across the 20 degree slope (facing -X): one foot is higher than the other and the pelvis drops so the
    // lower foot still reaches the ground.
    INFO("20 degree slope, standing across it");
    Session.PlacePlayer(SlopeCenterXM(1), (SlopeStartZM(1) + SlopeTopZM) * 0.5, -90.0f);
    REQUIRE(Session.Step(45).contains("result"));
    const auto* Foot = Session.Engine.GetWorld().TryGet<anim::FootPlacementComponent>(Session.Player);
    REQUIRE(Foot != nullptr);
    CHECK(Foot->Active);
    CHECK(std::abs(Foot->LeftFootTargetModel.y - Foot->RightFootTargetModel.y) > 0.03f);
    CHECK(Foot->PelvisHeightOffsetM < -0.01f);
    CheckFootOnSlope(Session, asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::LeftToes);
    CheckFootOnSlope(Session, asset::HumanoidBoneId::RightFoot, asset::HumanoidBoneId::RightToes);
}

TEST_CASE("Third Person Sample: slope station frames for review", "[game_project][third_person_sample][render][gpu]") {
    struct SlopeShot {
        std::string Name;
        usize SlopeIndex = 0;
        f32 PlayerYawDeg = 0.0f;
        f32 CameraYawDeg = 0.0f;
        f32 CameraPitchDeg = 0.0f;
    };
    // Camera yaw -90 looks toward -X from the open +X side; the side view shows how the feet meet each slope, and
    // across_20deg faces the player toward that camera, one foot uphill and one downhill.
    const std::array<SlopeShot, 5> Shots = {{
        {.Name = "overview", .SlopeIndex = 1, .PlayerYawDeg = 0.0f, .CameraYawDeg = 0.0f, .CameraPitchDeg = 14.0f},
        {.Name = "side_10deg", .SlopeIndex = 0, .PlayerYawDeg = 0.0f, .CameraYawDeg = -90.0f, .CameraPitchDeg = 4.0f},
        {.Name = "side_20deg", .SlopeIndex = 1, .PlayerYawDeg = 0.0f, .CameraYawDeg = -90.0f, .CameraPitchDeg = 4.0f},
        {.Name = "side_30deg", .SlopeIndex = 2, .PlayerYawDeg = 0.0f, .CameraYawDeg = -90.0f, .CameraPitchDeg = 4.0f},
        {.Name = "across_20deg",
         .SlopeIndex = 1,
         .PlayerYawDeg = 90.0f,
         .CameraYawDeg = -90.0f,
         .CameraPitchDeg = 6.0f},
    }};

    SlopeSession Session(true);
    if (!Session.Initialized) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping slope station capture");
        return;
    }
    Session.Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    const world::EntityId Camera = Session.Engine.GetWorld().FindEntityByName("PlayerCamera");
    auto* Rig = Session.Engine.GetWorld().TryGet<runtime::ThirdPersonCameraComponent>(Camera);
    REQUIRE(Rig != nullptr);
    REQUIRE(Session.Step(10).contains("result"));

    for (const SlopeShot& Shot : Shots) {
        INFO(Shot.Name);
        const bool Overview = Shot.Name == "overview";
        const f64 Z = Overview ? SlopeStartZM(0) - 1.5 : (SlopeStartZM(Shot.SlopeIndex) + SlopeTopZM) * 0.5;
        Session.PlacePlayer(SlopeCenterXM(Shot.SlopeIndex), Z, Shot.PlayerYawDeg);
        Rig->OrbitYawDeg = core::Degrees{Shot.CameraYawDeg};
        Rig->OrbitPitchDeg = core::Degrees{Shot.CameraPitchDeg};
        REQUIRE(Session.Step(45).contains("result"));
        render::ImageRgba8 Image;
        REQUIRE(Session.Engine.RenderAndCaptureOffscreen(Image, true));
        CHECK_FALSE(Image.Pixels.empty());
        (void)test::SaveTestImage(std::format("third_person_slopes_{}", Shot.Name), Image);
    }
    CHECK(Session.Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}
