#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"
#include "plana/world/ProfileTuningStore.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::physics {
class PhysicsWorld;
}

namespace plana::world {
class World;
}

namespace plana::gameplay {

// Generic 3rd-person spring-arm camera profile. Games define multiple named profiles
// (e.g. "default", "aim", "chase") and switch ThirdPersonCameraComponent::TuningProfile
// for smooth interpolated transitions without engine-side genre hardcoding.
struct CameraTuningParams {
    f32 ArmLengthM = 3.60f;
    core::Vec3 PivotOffset{0.0f, 1.52f, 0.0f};
    core::Vec3 ShoulderOffset{0.36f, 0.06f, 0.0f};

    f32 ProbeSphereRadiusM = 0.22f;
    f32 MinWallClearanceDistanceM = 0.45f;
    f32 CollisionRecoverRate = 7.5f;

    core::Degrees PitchMinDeg{-52.0f};
    core::Degrees PitchMaxDeg{70.0f};
    f32 LookSensitivityDegPerUnit = 0.22f;

    core::Degrees BaseFovDeg{58.0f};

    f32 ProfileBlendDurationSec = 0.32f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CameraTuningTraits {
    using Params = CameraTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{
        .SchemaVersion = 2,
        .StrictSchemaVersion = false,
        .RequireProfileOnLoad = false
    };
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "camera";
    }
    [[nodiscard]] static core::Result<void> Validate(const Params& Candidate);
};

// Named-profile `Tuning` store for CameraTuningParams (see world::ProfileTuningStore).
using CameraTuningStore = world::ProfileTuningStore<CameraTuningTraits>;

// First-person camera profile (FirstPersonCameraComponent::TuningProfile): how the view turns and how wide it is.
struct FirstPersonCameraTuningParams {
    f32 LookSensitivityDegPerUnit = 0.22f;
    core::Degrees PitchMinDeg{-85.0f};
    core::Degrees PitchMaxDeg{85.0f};
    core::Degrees FovDeg{75.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FirstPersonCameraTuningTraits {
    using Params = FirstPersonCameraTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{
        .SchemaVersion = 1,
        .StrictSchemaVersion = false,
        .RequireProfileOnLoad = false
    };
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "first_person_camera";
    }
    [[nodiscard]] static core::Result<void> Validate(const Params& Candidate);
};

// Named-profile `Tuning` store for FirstPersonCameraTuningParams (see world::ProfileTuningStore).
using FirstPersonCameraTuningStore = world::ProfileTuningStore<FirstPersonCameraTuningTraits>;

struct ThirdPersonCameraComponent {
    bool Enabled = true;
    // The entity the camera follows (saved as its Uuid). Game code sets it, usually to the character it gives a player;
    // a new Target starts the rig over (ThirdPersonCameraRuntime.Followed).
    world::EntityRef Target{};

    // Optional entity that replaces Target as the pivot the rig follows, set by game logic every tick (e.g. a moving
    // platform the player rides). When set and alive, pivot/velocity/heading follow PivotOverride and both Target and
    // PivotOverride are ignored by spring-arm wall probes.
    world::EntityRef PivotOverride{};

    core::StringId TuningProfile = world::DefaultTuningProfile;
    // Window mode: lock the mouse while this rig is active so look needs no held button (switching to another window
    // unlocks it, a click in the view locks it again). Off = look by dragging with the right mouse button.
    bool LockMouse = false;

    // Look direction the rig starts with; after that the rig owns it (ThirdPersonCameraRuntime.OrbitYawDeg) and a
    // game turns it with a CameraAimRequest. Positive pitch looks down.
    core::Degrees StartYawDeg{0.0f};
    core::Degrees StartPitchDeg{16.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

// What the spring-arm rig computes for a ThirdPersonCameraComponent entity (runtime only, never saved): the camera rig
// adds it and is its only writer (AGENTS.md rule `write-owner`).
struct ThirdPersonCameraRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = ThirdPersonCameraComponent;

    // Look direction (positive pitch looks down), turned by the look input and CameraAimRequest.
    core::Degrees OrbitYawDeg{0.0f};
    core::Degrees OrbitPitchDeg{16.0f};
    f32 CurrentArmLengthM = 3.60f;
    f32 CurrentProfileBlend = 1.0f;
    bool WallOccluded = false;

    // Profile switching blends from the parameters in use when TuningProfile changed.
    core::StringId ActiveBlendTargetProfile;
    CameraTuningParams BlendStartParams{};
    bool HasInitializedBlend = false;
    // The Target the rig followed last tick; when the rig gets another one (a respawn) it starts over at once.
    world::EntityRef Followed{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// First-person camera (on an entity with Camera; it sets the Projection field of view when there is one): sits at
// the target's eye position and turns with the look input. Look sensitivity, pitch limits and the field of view come
// from its first_person_camera tuning profile (FirstPersonCameraTuningParams). The target character's
// CharacterMoveInput.ReferenceYawRad follows the camera yaw, so movement is relative to where the player looks (the
// game's input system sets it, see ApplyPlayerCharacterInput).
struct FirstPersonCameraComponent {
    bool Enabled = true;
    // The character the camera rides on (saved as its Uuid). Game code sets it, as ThirdPersonCamera.Target.
    world::EntityRef Target{};
    core::StringId TuningProfile = world::DefaultTuningProfile;
    // Same as ThirdPersonCamera.LockMouse; first-person look is usually played with the mouse locked.
    bool LockMouse = true;
    // Eye position relative to the target's Transform position (the character's feet), in world axes.
    core::Vec3 EyeOffsetM{0.0f, 1.6f, 0.0f};

    // Look direction the camera starts with, as ThirdPersonCamera.StartYawDeg.
    core::Degrees StartYawDeg{0.0f};
    core::Degrees StartPitchDeg{0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What the first-person rig computes for a FirstPersonCameraComponent entity (runtime only, never saved): its look
// direction, turned by the look input and CameraAimRequest. Positive pitch looks down.
struct FirstPersonCameraRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = FirstPersonCameraComponent;

    core::Degrees YawDeg{0.0f};
    core::Degrees PitchDeg{0.0f};
    bool HasStarted = false;
    // As ThirdPersonCameraRuntime.Followed: another Target starts the look over.
    world::EntityRef Followed{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Turns a ThirdPersonCamera or FirstPersonCamera rig to look along YawDeg / PitchDeg (positive pitch looks down; the
// pitch is kept inside the rig's tuning limits). Taken by gameplay.camera_rig.
struct CameraAimRequest {
    world::EntityRef Camera{};
    core::Degrees YawDeg{0.0f};
    core::Degrees PitchDeg{0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where a rig places its camera for one drawn frame (CameraRigEngine::ResolveThirdPersonView).
struct CameraRigView {
    core::WorldPosition64 Position{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// What a camera rig step reads and writes: the rigs, the cameras they move and the players whose look turns them.
using CameraRigStepWorld = world::SystemWorld<
    world::Reads<
        world::CameraComponent,
        ThirdPersonCameraComponent,
        FirstPersonCameraComponent,
        PlayerComponent,
        PlayerInputs,
        world::FixedTime,
        physics::PhysicsWorld>,
    world::Writes<
        world::TransformComponent,
        world::ProjectionComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraRuntimeComponent>,
    world::Sends<>,
    world::Takes<CameraAimRequest>>;

// What the camera drawn between ticks reads of its rig (CameraRigEngine::ResolveFirstPersonLook and the rest): the
// rigs, their last tick and the players who steer their targets.
using CameraRigDrawWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        world::ChildOfComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent,
        PlayerComponent>,
    world::Writes<>>;

// Instance-owned camera rigs: the 3rd-person spring arm (Jolt sphere-sweep wall avoidance, smooth named profile
// transitions, an optional pivot override entity) and the first-person camera.
class CameraRigEngine {
public:
    // An engine service (plana/world/EngineService.h): gameplay.camera_rig reaches it through its view.
    static constexpr std::string_view ServiceName = "CameraRigEngine";

    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] CameraTuningStore& GetCameraTuning() noexcept {
        return Tuning;
    }
    [[nodiscard]] const CameraTuningStore& GetCameraTuning() const noexcept {
        return Tuning;
    }
    [[nodiscard]] FirstPersonCameraTuningStore& GetFirstPersonCameraTuning() noexcept {
        return FirstPersonTuning;
    }
    [[nodiscard]] const FirstPersonCameraTuningStore& GetFirstPersonCameraTuning() const noexcept {
        return FirstPersonTuning;
    }

    // Updates all enabled ThirdPersonCameraComponent and FirstPersonCameraComponent entities deterministically by the
    // tick's FixedTime. A rig turns by the look input (PlayerInputs) of the player who steers its Target
    // (PlayerComponent.Controlled), none without one. Returns true if at least one camera rig updated.
    [[nodiscard]] bool Step(CameraRigStepWorld TargetWorld);

    // The local rotation an enabled first-person rig on CameraEntity would have after its last Step turned it by
    // PendingLookDelta more (this machine's look input no tick has taken yet; only when the slot 0 player steers its
    // Target), for the camera drawn between ticks; nullopt for any other camera. Reads the world only.
    [[nodiscard]] std::optional<core::Quat> ResolveFirstPersonLook(
        CameraRigDrawWorld SourceWorld,
        world::EntityId CameraEntity,
        const core::Vec2& PendingLookDelta
    ) const;

    // Where an enabled spring arm on CameraEntity would place the camera after its last Step turned it by
    // PendingLookDelta more (as for ResolveFirstPersonLook) and its pivot moved by PivotDrawOffset (the pivot as drawn
    // between ticks minus its tick place), sweeping the arm against walls again; nullopt for any other camera or one
    // under a parent. Reads only.
    [[nodiscard]] std::optional<CameraRigView> ResolveThirdPersonView(
        CameraRigDrawWorld SourceWorld,
        const physics::PhysicsWorld& Physics,
        world::EntityId CameraEntity,
        const core::Vec2& PendingLookDelta,
        const core::DVec3& PivotDrawOffset
    ) const;
    // The entity a spring arm on CameraEntity orbits (its PivotOverride, else its Target); invalid for any other
    // camera.
    [[nodiscard]] world::EntityId FindThirdPersonPivot(
        CameraRigDrawWorld SourceWorld,
        world::EntityId CameraEntity
    ) const;

    // True when a rig updated by the last Step asked for the mouse to be locked (LockMouse).
    [[nodiscard]] bool WantsMouseLock() const noexcept {
        return LastMouseLockRigCount > 0u;
    }

    [[nodiscard]] core::Json Inspect() const;

private:
    CameraTuningStore Tuning;
    FirstPersonCameraTuningStore FirstPersonTuning;
    u32 LastActiveRigCount = 0;
    u32 LastMouseLockRigCount = 0;
};

}  // namespace plana::gameplay
