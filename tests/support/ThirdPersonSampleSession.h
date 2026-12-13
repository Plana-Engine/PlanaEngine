#pragma once

// A running Third Person Sample for the station and motion quality tests (TestThirdPersonSlopes.cpp,
// TestThirdPersonStations.cpp, TestMotionQuality.cpp, TestMotionReviewMovies.cpp): the sample scene with the player,
// moved like game code moves it, plus bone and ground queries.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <optional>
#include <utility>

#include "GameplayWriteKey.h"
#include "TestPlayerJoin.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::test {

// Where a ThirdPersonSampleSession starts.
enum class SampleSessionStart : u8 {
    PlayerJoined,  // After the first tick: the player has its character (ThirdPersonSampleSession::Player).
    BeforeFirstTick,  // Nothing simulated yet, for tests that count or record every tick; Player is not set.
};

class ThirdPersonSampleSession final {
public:
    // FrameReadback reads every rendered frame back for a movie recorder (RuntimeConfig::EnableFrameReadback).
    explicit ThirdPersonSampleSession(
        bool WithGraphics,
        u32 Width = 960,
        u32 Height = 540,
        bool FrameReadback = false,
        SampleSessionStart Start = SampleSessionStart::PlayerJoined
    ) {
        PreviousConsole = core::Logger::IsConsoleEnabled();
        core::Logger::SetConsoleEnabled(false);
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-third-person-stations";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = WithGraphics ? runtime::GraphicsMode::Enabled : runtime::GraphicsMode::Disabled;
        Config.EnableGpuValidation = WithGraphics;
#if defined(PLANA_TEST_CONTENT_DIR)
        Config.ContentRootDirectory = PLANA_TEST_CONTENT_DIR;
#else
        Config.ContentRootDirectory = (std::filesystem::current_path() / "content").string();
#endif
        Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;
        Config.GameModule = &Module;
        Config.Window.Width = Width;
        Config.Window.Height = Height;
        Config.EnableFrameReadback = FrameReadback;
        Initialized = Engine.Initialize(Config).has_value();
        if (Initialized) {
            if (Start == SampleSessionStart::PlayerJoined) {
                test::StepJoinTick(Engine);
                Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
            }
            Dispatcher.emplace(Engine);
        }
    }
    // Without graphics, so no size or readback.
    explicit ThirdPersonSampleSession(SampleSessionStart Start)
        : ThirdPersonSampleSession(false, 960, 540, false, Start) {}
    ~ThirdPersonSampleSession() {
        Dispatcher.reset();
        Engine.Shutdown();
        core::Logger::SetConsoleEnabled(PreviousConsole);
    }
    ThirdPersonSampleSession(const ThirdPersonSampleSession&) = delete;
    ThirdPersonSampleSession& operator=(const ThirdPersonSampleSession&) = delete;

    // Places the player at Position facing YawDeg (0 = +Z) on the next tick, like game code does: a TeleportRequest.
    void PlacePlayer(const core::WorldPosition64& Position, f32 YawDeg) {
        const core::Quat Facing = glm::angleAxis(glm::radians(YawDeg), core::Vec3{0.0f, 1.0f, 0.0f});
        Engine.GetWorld().SendRequest(
            physics::TeleportRequest{
                .Target = Engine.GetWorld().MakeRef(Player),
                .Position = Position,
                .Rotation = Facing
            }
        );
    }

    // Turns the spring-arm camera; movement input is relative to its yaw (0 = forward is +Z, 180 = forward is -Z).
    void SetCamera(f32 YawDeg, f32 PitchDeg) {
        const world::EntityId Camera = Engine.GetWorld().FindEntityByName("PlayerCamera");
        // The start look covers a rig that has not run yet; a running rig's own look is set directly (tests hold
        // every module's write key) so it holds from the next tick's input.
        auto* Rig = Engine.GetWorld().TryGet<gameplay::ThirdPersonCameraComponent>(Camera);
        REQUIRE(Rig != nullptr);
        Rig->StartYawDeg = core::Degrees{YawDeg};
        Rig->StartPitchDeg = core::Degrees{PitchDeg};
        if (auto* Look = Engine.GetWorld()
                             .TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(gameplay::GameplayWrite, Camera)) {
            Look->OrbitYawDeg = core::Degrees{YawDeg};
            Look->OrbitPitchDeg = core::Degrees{PitchDeg};
        }
    }

    // Steps Frames ticks; with Forward set, holds the move stick forward on each of them.
    void Step(i32 Frames, bool Forward = false) {
        if (Forward) {
            StepWithStick(Frames, core::Vec2{0.0f, 1.0f}, false);
            return;
        }
        ExecuteStep({{"frames", Frames}});
    }

    // Steps Frames ticks holding the move stick at MoveAxis (x = right, y = forward, relative to the camera yaw) and,
    // when Sprint is set, the sprint action; with Jump set, presses jump on the first tick.
    void StepWithStick(i32 Frames, core::Vec2 MoveAxis, bool Sprint, bool Jump = false) {
        core::Json Input = {{"move_axis", {MoveAxis.x, MoveAxis.y}}};
        Input["actions"] = core::Json::MakeArray();
        if (Sprint) {
            Input["actions"].PushBack("sprint");
        }
        core::Json Inputs = core::Json::MakeArray();
        for (i32 Frame = 0; Frame < Frames; ++Frame) {
            core::Json FrameInput = Input;
            if (Jump && Frame == 0) {
                FrameInput["actions"].PushBack("jump");
            }
            Inputs.PushBack(std::move(FrameInput));
        }
        ExecuteStep({{"frames", Frames}, {"inputs", std::move(Inputs)}});
    }

    [[nodiscard]] const world::TransformComponent& PlayerTransform() const {
        const auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(Player);
        REQUIRE(Transform != nullptr);
        return *Transform;
    }

    [[nodiscard]] const physics::CharacterControllerRuntimeComponent& PlayerCharacter() const {
        const auto* Character = Engine.GetWorld().TryGet<physics::CharacterControllerRuntimeComponent>(Player);
        REQUIRE(Character != nullptr);
        return *Character;
    }

    [[nodiscard]] const anim::FootPlacementRuntimeComponent& PlayerFootPlacement() const {
        const auto* Foot = Engine.GetWorld().TryGet<anim::FootPlacementRuntimeComponent>(Player);
        REQUIRE(Foot != nullptr);
        return *Foot;
    }

    // World position of a humanoid bone after animation and IK, or nothing when the avatar does not map it.
    [[nodiscard]] std::optional<core::WorldPosition64> BoneWorldPosition(asset::HumanoidBoneId Bone) const {
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Player);
        const auto ModelMatrices = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Player);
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

    // Height of the static ground straight below Position (a ray from 0.5 m above it), or nothing when none is hit.
    [[nodiscard]] std::optional<f64> GroundHeightBelow(const core::WorldPosition64& Position) const {
        physics::RaycastQuery Ray{};
        Ray.Origin = Position.Translated(core::Vec3{0.0f, 0.5f, 0.0f});
        Ray.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
        Ray.MaxDistance = 4.0;  // reaches the ground from a foot at the top of a jump
        Ray.LayerMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld);
        Ray.IgnoreEntity1 = Player;
        const physics::RaycastHit Hit = Engine.GetPhysicsWorld().RaycastClosest(Ray);
        if (!Hit.Hit) {
            return std::nullopt;
        }
        return Hit.Position.Y;
    }

    // Height of a bone above the static ground right under it.
    [[nodiscard]] std::optional<f64> BoneHeightAboveGroundM(asset::HumanoidBoneId Bone) const {
        const std::optional<core::WorldPosition64> Position = BoneWorldPosition(Bone);
        if (!Position.has_value()) {
            return std::nullopt;
        }
        const std::optional<f64> GroundY = GroundHeightBelow(*Position);
        if (!GroundY.has_value()) {
            return std::nullopt;
        }
        return Position->Y - *GroundY;
    }

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    world::EntityId Player{};
    bool Initialized = false;

private:
    void ExecuteStep(const core::Json& Params) {
        if (!Dispatcher.has_value()) {
            FAIL("the sample did not start");
            return;
        }
        const core::Json Response = Dispatcher->ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "sim_step"},
            {"params", Params},
        });
        REQUIRE(Response.Contains("result"));
    }

    bool PreviousConsole = false;
    std::optional<agent::AgentDispatcher> Dispatcher;
};

}  // namespace plana::test
