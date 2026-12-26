#pragma once

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <span>
#include <utility>

#include "GameSession.h"
#include "GameplayWriteKey.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::test {

class ThirdPersonSampleSession final {
public:
    explicit ThirdPersonSampleSession(
        bool WithGraphics,
        u32 Width = 960,
        u32 Height = 540,
        bool FrameReadback = false,
        SessionStart Start = SessionStart::PlayerJoined,
        runtime::InputRecordingMode Recording = runtime::InputRecordingMode::InputAndKeyframes
    )
        : Game(MakeConfig(WithGraphics, Width, Height, FrameReadback, Recording), Start) {
        if (Initialized && Start == SessionStart::PlayerJoined) {
            Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
        }
    }
    explicit ThirdPersonSampleSession(
        SessionStart Start,
        runtime::InputRecordingMode Recording = runtime::InputRecordingMode::InputAndKeyframes
    )
        : ThirdPersonSampleSession(false, 960, 540, false, Start, Recording) {}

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

    void SetCamera(f32 YawDeg, f32 PitchDeg) {
        const world::EntityId Camera = Engine.GetWorld().FindEntityByName("PlayerCamera");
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

    void Step(i32 Frames, bool Forward = false) {
        if (Forward) {
            StepWithStick(Frames, core::Vec2{0.0f, 1.0f}, false);
            return;
        }
        Game.Step(Frames);
    }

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
        Game.StepWithInputs(Frames, Inputs);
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

    [[nodiscard]] std::optional<f64> GroundHeightBelow(const core::WorldPosition64& Position) const {
        const physics::PhysicsWorld& Physics = Engine.GetPhysicsWorld();
        physics::RaycastQuery Ray{};
        Ray.Origin = Position.Translated(core::Vec3{0.0f, 0.5f, 0.0f});
        Ray.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
        Ray.MaxDistance = 4.0;  // reaches the ground from a foot at the top of a jump
        Ray.Filter.LayerMask = Physics.LayerBit(physics::DefaultPhysicsLayer);
        Ray.Filter.MotionMask = physics::StaticBodyMotionMask;
        Ray.Filter.IgnoreEntities = std::span<const world::EntityId>(&Player, 1u);
        const physics::RaycastHit Hit = Physics.RaycastClosest(Ray);
        if (!Hit.Hit) {
            return std::nullopt;
        }
        return Hit.Position.Y;
    }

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

private:
    [[nodiscard]] static runtime::RuntimeConfig MakeConfig(
        bool WithGraphics,
        u32 Width,
        u32 Height,
        bool FrameReadback,
        runtime::InputRecordingMode Recording
    ) {
        runtime::RuntimeConfig Config =
            MakeGameSessionConfig("plana-third-person-stations", "game://scenes/third_person_sample.scene.json");
        Config.Graphics = WithGraphics ? runtime::GraphicsMode::Required : runtime::GraphicsMode::Off;
        Config.EnableGpuValidation = WithGraphics;
        Config.InputRecording = Recording;
        Config.Window.Width = Width;
        Config.Window.Height = Height;
        Config.EnableFrameReadback = FrameReadback;
        return Config;
    }

    GameSession<games::third_person_sample::ThirdPersonSampleModule> Game;

public:
    runtime::Runtime& Engine = Game.Engine;
    const bool Initialized = Game.Initialized;
    world::EntityId Player{};  // Not set when the session starts before the first tick.
};

}  // namespace plana::test
