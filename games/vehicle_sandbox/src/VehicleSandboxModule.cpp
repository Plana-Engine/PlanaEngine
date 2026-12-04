#include "plana/games/vehicle_sandbox/VehicleSandboxModule.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/runtime/CameraRigSystem.h"
#include "plana/world/Components.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

namespace plana::games::vehicle_sandbox {

namespace {

[[nodiscard]] core::WorldPosition64 FindSafeVehicleExitPosition(
    const gameplay::GamePhysics& Physics,
    world::EntityId CharacterEntity,
    world::EntityId VehicleEntity,
    const core::WorldPosition64& VehiclePosition,
    const core::Quat& VehicleRotation,
    const VehicleGameplayTuningParams& VehicleGameplay,
    const physics::CharacterTuningParams& CharacterTuning
) {
    const f32 TotalHalfHeight = CharacterTuning.StandingCapsuleHalfHeightM + CharacterTuning.CapsuleRadiusM;
    const core::WorldPosition64 SweepOrigin =
        VehiclePosition.Translated(VehicleRotation * core::Vec3{0.0f, TotalHalfHeight + 0.35f, 0.0f});

    const std::array<core::Vec3, 3> Candidates = {{
        VehicleGameplay.LeftExitLocalOffset,
        VehicleGameplay.RightExitLocalOffset,
        VehicleGameplay.TopExitLocalOffset,
    }};

    const u32 ObstacleMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld) |
        physics::LayerBit(physics::PhysicsLayer::DynamicProp) |
        physics::LayerBit(physics::PhysicsLayer::VehicleChassis);

    for (usize Index = 0; Index < Candidates.size(); ++Index) {
        const core::WorldPosition64 FootCandidate = VehiclePosition.Translated(VehicleRotation * Candidates[Index]);
        const core::WorldPosition64 CapsuleCenterCandidate =
            FootCandidate.Translated(core::Vec3{0.0f, TotalHalfHeight + 0.05f, 0.0f});

        physics::CapsuleSweepQuery Sweep{};
        Sweep.Start = SweepOrigin;
        Sweep.End = CapsuleCenterCandidate;
        Sweep.Radius = CharacterTuning.CapsuleRadiusM * 0.92f;
        Sweep.HalfHeight = CharacterTuning.StandingCapsuleHalfHeightM * 0.90f;
        Sweep.LayerMask = ObstacleMask;
        Sweep.IgnoreEntity1 = VehicleEntity;
        Sweep.IgnoreEntity2 = CharacterEntity;

        const physics::SweepHit Hit = Physics.SweepCapsuleClosest(Sweep);
        if (!Hit.Hit || Index + 1u == Candidates.size()) {
            physics::RaycastQuery FloorRay{};
            FloorRay.Origin = FootCandidate.Translated(core::Vec3{0.0f, 1.10f, 0.0f});
            FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
            FloorRay.MaxDistance = 2.40;
            FloorRay.LayerMask = ObstacleMask;
            FloorRay.IgnoreEntity1 = VehicleEntity;
            FloorRay.IgnoreEntity2 = CharacterEntity;
            const physics::RaycastHit FloorHit = Physics.RaycastClosest(FloorRay);
            if (FloorHit.Hit && Index + 1u < Candidates.size()) {
                return FloorHit.Position.Translated(core::Vec3{0.0f, 0.02f, 0.0f});
            }
            return FootCandidate;
        }
    }

    return VehiclePosition.Translated(VehicleRotation * VehicleGameplay.TopExitLocalOffset);
}

[[nodiscard]] std::string_view ResolveVehicleGameplayProfile(
    const world::World& ActiveWorld,
    world::EntityId VehicleEntity,
    const physics::VehicleComponent& Vehicle
) {
    if (const auto* VehicleGame = ActiveWorld.TryGet<VehicleGameplayComponent>(VehicleEntity);
        VehicleGame != nullptr && !VehicleGame->GameplayTuningProfile.empty()) {
        return VehicleGame->GameplayTuningProfile;
    }
    return Vehicle.TuningProfile;
}

}  // namespace

void VehicleSandboxModule::OnRegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<VehicleOccupantComponent>();
    TargetWorld.RegisterComponent<VehicleGameplayComponent>();
    TargetWorld.RegisterComponent<PedestrianImpactComponent>();
}

void VehicleSandboxModule::RegisterVehicleInputContext(gameplay::GameInputContexts& InputContexts) const {
    if (InputContexts.HasContext("Vehicle")) {
        return;
    }

    platform::InputContextBindings VehicleContext{};
    VehicleContext.BlocksGameplayContexts = false;
    VehicleContext.EvaluateMoveVector = false;
    VehicleContext.Actions["interact"] = {platform::InputButton::Interact};
    VehicleContext.Actions["camera_toggle"] = {platform::InputButton::CameraToggle};
    VehicleContext.Actions["handbrake"] = {platform::InputButton::Jump, platform::InputButton::AuxiliaryAction1};
    VehicleContext.Actions["horn"] = {platform::InputButton::AuxiliaryAction2};
    VehicleContext.Actions["shift_up"] = {platform::InputButton::AuxiliaryAction3};
    VehicleContext.Actions["shift_down"] = {platform::InputButton::AuxiliaryAction4};

    platform::InputAxisBinding ThrottleAxis{};
    ThrottleAxis.PositiveButton = platform::InputButton::MoveForward;
    ThrottleAxis.UseRightTrigger = true;
    ThrottleAxis.MinValue = 0.0f;
    ThrottleAxis.MaxValue = 1.0f;
    VehicleContext.Axes["throttle"] = ThrottleAxis;

    platform::InputAxisBinding BrakeAxis{};
    BrakeAxis.PositiveButton = platform::InputButton::MoveBackward;
    BrakeAxis.UseLeftTrigger = true;
    BrakeAxis.MinValue = 0.0f;
    BrakeAxis.MaxValue = 1.0f;
    VehicleContext.Axes["brake"] = BrakeAxis;

    platform::InputAxisBinding SteerAxis{};
    SteerAxis.PositiveButton = platform::InputButton::MoveRight;
    SteerAxis.NegativeButton = platform::InputButton::MoveLeft;
    SteerAxis.UseMoveAxisX = true;
    SteerAxis.UseLeftStickX = true;
    SteerAxis.UseSignedAxisCurve = true;
    SteerAxis.MinValue = -1.0f;
    SteerAxis.MaxValue = 1.0f;
    VehicleContext.Axes["steer"] = SteerAxis;

    InputContexts.RegisterContext("Vehicle", std::move(VehicleContext));
}

bool VehicleSandboxModule::OnInitialize(gameplay::GameModuleContext& Context) {
    GameplayTuning.ResetDefaults();
    ImpactTuning.ResetDefaults();

    if (Context.TuningRegistry != nullptr) {
        world::RegisterProfiledTuningDomain<VehicleGameplayTuningStore, VehicleGameplayTuningParams>(
            *Context.TuningRegistry,
            "vehicle_gameplay",
            "Vehicle Gameplay Tuning",
            "game://config/vehicle_gameplay_tuning.json",
            GameplayTuning
        );
        world::RegisterProfiledTuningDomain<PedestrianImpactTuningStore, PedestrianImpactTuningParams>(
            *Context.TuningRegistry,
            "pedestrian_impact",
            "Pedestrian Impact Tuning",
            "game://config/pedestrian_impact_tuning.json",
            ImpactTuning
        );
    }

    RegisterVehicleInputContext(Context.InputContexts);
    return true;
}

void VehicleSandboxModule::OnSceneLoaded(gameplay::GameModuleContext& Context) {
    if (Context.ActiveWorld == nullptr) {
        return;
    }
    world::World& WorldRef = *Context.ActiveWorld;

    // Ensure every CharacterController entity in a vehicle sandbox scene can enter/exit vehicles.
    std::vector<world::EntityId> CharsNeedingOccupant;
    WorldRef.EachDeterministic<physics::CharacterControllerComponent>(
        [&](world::EntityId Entity, const physics::CharacterControllerComponent& Character) {
            if (Character.Enabled && WorldRef.TryGet<VehicleOccupantComponent>(Entity) == nullptr) {
                CharsNeedingOccupant.push_back(Entity);
            }
        }
    );
    for (const world::EntityId Entity : CharsNeedingOccupant) {
        WorldRef.AddOrReplace<VehicleOccupantComponent>(Entity, VehicleOccupantComponent{});
    }

    // Ensure every VehicleComponent entity has a VehicleGameplayComponent for occupancy & assists.
    std::vector<std::pair<world::EntityId, std::string>> VehiclesNeedingGameplay;
    WorldRef.EachDeterministic<physics::VehicleComponent>([&](world::EntityId Entity,
                                                              const physics::VehicleComponent& Vehicle) {
        if (Vehicle.Enabled && WorldRef.TryGet<VehicleGameplayComponent>(Entity) == nullptr) {
            VehiclesNeedingGameplay.emplace_back(Entity, Vehicle.TuningProfile);
        }
    });
    for (const auto& [Entity, Profile] : VehiclesNeedingGameplay) {
        VehicleGameplayComponent GameComponent{};
        GameComponent.GameplayTuningProfile = Profile;
        WorldRef.AddOrReplace<VehicleGameplayComponent>(Entity, std::move(GameComponent));
    }

    // Every ragdoll character can be knocked down by high-speed hits unless the scene says otherwise.
    std::vector<world::EntityId> RagdollsNeedingImpact;
    WorldRef.EachDeterministic<physics::RagdollComponent>([&](world::EntityId Entity,
                                                              const physics::RagdollComponent&) {
        if (WorldRef.TryGet<PedestrianImpactComponent>(Entity) == nullptr) {
            RagdollsNeedingImpact.push_back(Entity);
        }
    });
    for (const world::EntityId Entity : RagdollsNeedingImpact) {
        WorldRef.AddOrReplace<PedestrianImpactComponent>(Entity, PedestrianImpactComponent{});
    }

    RegisterVehicleInputContext(Context.InputContexts);
    SyncInputContextForPlayer(WorldRef, Context.InputContexts);
}

void VehicleSandboxModule::SyncInputContextForPlayer(
    world::World& ActiveWorld,
    gameplay::GameInputContexts& InputContexts
) const {
    const std::string CurrentContext = InputContexts.GetActiveContext();
    if (CurrentContext == "Ui" || CurrentContext == "FreeCamera") {
        return;
    }
    bool HasPlayer = false;
    bool PlayerInVehicle = false;
    ActiveWorld.EachDeterministic<physics::CharacterControllerComponent, VehicleOccupantComponent>(
        [&](world::EntityId /*Entity*/,
            const physics::CharacterControllerComponent& Character,
            const VehicleOccupantComponent& Occlusion) {
            if (Character.Enabled && Character.PlayerControlled && Occlusion.Enabled && !HasPlayer) {
                HasPlayer = true;
                PlayerInVehicle = Occlusion.IsInVehicle();
            }
        }
    );
    if (HasPlayer) {
        InputContexts.SetActiveContext(PlayerInVehicle ? "Vehicle" : "Default");
    }
}

bool VehicleSandboxModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) {
    using HandlerFunction = void (VehicleSandboxModule::*)(gameplay::GameModuleContext&, const gameplay::GameStepInfo&);
    const auto Add = [&](std::string Name,
                         gameplay::GameSystemStage Stage,
                         std::vector<std::string> After,
                         std::vector<std::string> Before,
                         std::vector<std::string> Reads,
                         std::vector<std::string> Writes,
                         HandlerFunction Handler) {
        gameplay::GameSystemDescription Description{};
        Description.Name = std::move(Name);
        Description.Stage = Stage;
        Description.After = std::move(After);
        Description.Before = std::move(Before);
        Description.Reads = std::move(Reads);
        Description.Writes = std::move(Writes);
        Description.Run = [this, Handler](gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step) {
            (this->*Handler)(Context, Step);
        };
        return Systems.Add(std::move(Description), OutError);
    };

    // Input routing runs after the engine's player bridge; vehicle commands, then hit knockdown requests, before
    // the engine's ragdoll activation and physics sync; occupant sync before, and the seated pose / steering Hand
    // IK after, the humanoid post-physics sync, ahead of the camera rig.
    return Add("vehicle_sandbox.input",
               gameplay::GameSystemStage::Input,
               {"runtime.player_character_input"},
               {},
               {"CharacterController", "Vehicle"},
               {"VehicleOccupant", "VehicleGameplay"},
               &VehicleSandboxModule::HandleInputStage) &&
        Add("vehicle_sandbox.pre_physics",
            gameplay::GameSystemStage::PrePhysics,
            {"runtime.root_motion_handoff"},
            {"runtime.ragdoll_activation"},
            {"Ragdoll", "RigidBody"},
            {"Transform", "CharacterController", "Vehicle", "VehicleGameplay", "VehicleOccupant"},
            &VehicleSandboxModule::HandlePrePhysicsStage) &&
        Add("vehicle_sandbox.ragdoll_impact",
            gameplay::GameSystemStage::PrePhysics,
            {"vehicle_sandbox.pre_physics"},
            {"runtime.ragdoll_activation"},
            {"Transform", "CharacterController", "Vehicle", "VehicleOccupant"},
            {"Ragdoll", "PedestrianImpact"},
            &VehicleSandboxModule::HandleRagdollImpactStage) &&
        Add("vehicle_sandbox.post_physics",
            gameplay::GameSystemStage::PostPhysics,
            {},
            {"runtime.humanoid_post_physics"},
            {"Name", "RigidBody", "Vehicle", "VehicleOccupant"},
            {"Transform", "CharacterController", "ThirdPersonCamera"},
            &VehicleSandboxModule::HandlePostPhysicsStage) &&
        Add("vehicle_sandbox.pre_anim",
            gameplay::GameSystemStage::PostPhysics,
            {"runtime.humanoid_post_physics"},
            {"runtime.camera_rig"},
            {"Vehicle", "VehicleOccupant"},
            {"Animator", "HandIk"},
            &VehicleSandboxModule::HandlePreAnimationStage);
}

void VehicleSandboxModule::HandleInputStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step) {
    world::World& WorldRef = *Context.ActiveWorld;
    const platform::ResolvedInputActions& Resolved = *Step.ResolvedInput;

    // Driving commands go straight into the occupied vehicle (interaction arrives on CharacterController).
    WorldRef.EachDeterministic<physics::CharacterControllerComponent, VehicleOccupantComponent>(
        [&](world::EntityId /*Entity*/,
            const physics::CharacterControllerComponent& Character,
            VehicleOccupantComponent& Occlusion) {
            if (!Character.Enabled || !Character.PlayerControlled || !Occlusion.Enabled || !Occlusion.IsInVehicle()) {
                return;
            }
            const world::EntityId VehicleEntity = WorldRef.Resolve(Occlusion.OccupiedVehicle);
            auto* Vehicle =
                VehicleEntity.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(VehicleEntity) : nullptr;
            if (Vehicle == nullptr) {
                return;
            }
            Vehicle->ThrottleInput = Resolved.GetAxis("throttle");
            Vehicle->BrakeInput = Resolved.GetAxis("brake");
            Vehicle->SteerInput = Resolved.GetAxis("steer");
            Vehicle->HandbrakeInput = Resolved.IsActionDown("handbrake");
            if (auto* VehicleGame = WorldRef.TryGet<VehicleGameplayComponent>(VehicleEntity)) {
                VehicleGame->HornActive = Resolved.IsActionDown("horn");
            }
        }
    );
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void VehicleSandboxModule::HandlePrePhysicsStage(
    gameplay::GameModuleContext& Context,
    const gameplay::GameStepInfo& Step
) {
    world::World& WorldRef = *Context.ActiveWorld;
    const gameplay::GamePhysics& Physics = Context.Physics;
    const auto DeltaSec = static_cast<f32>(Step.DeltaSec);

    // 1. Clean up stale vehicle occupancy if driver died or entered Ragdoll.
    WorldRef.EachDeterministic<physics::VehicleComponent, VehicleGameplayComponent>(
        [&](world::EntityId VehicleEntity, physics::VehicleComponent& Vehicle, VehicleGameplayComponent& VehicleGame) {
            if (!VehicleGame.Driver.IsSet()) {
                return;
            }
            const world::EntityId DriverEntity = WorldRef.Resolve(VehicleGame.Driver);
            const auto* Occlusion =
                DriverEntity.IsValid() ? WorldRef.TryGet<VehicleOccupantComponent>(DriverEntity) : nullptr;
            const auto* DriverCharacter =
                DriverEntity.IsValid() ? WorldRef.TryGet<physics::CharacterControllerComponent>(DriverEntity) : nullptr;
            const bool DriverRagdolled =
                (DriverCharacter != nullptr && DriverCharacter->State == physics::CharacterMovementState::Ragdoll);
            if (Occlusion == nullptr || !Occlusion->Enabled || !Occlusion->IsInVehicle() ||
                WorldRef.Resolve(Occlusion->OccupiedVehicle) != VehicleEntity || DriverRagdolled) {
                VehicleGame.Driver.Reset();
                VehicleGame.HornActive = false;
                Vehicle.ThrottleInput = 0.0f;
                Vehicle.BrakeInput = 0.0f;
                Vehicle.SteerInput = 0.0f;
                Vehicle.HandbrakeInput = false;
                Vehicle.ParkingBrakeEngaged = true;
            }
        }
    );

    // 2. Step vehicle enter / drive / exit state machine for all VehicleOccupant entities.
    WorldRef
        .EachDeterministic<world::TransformComponent, physics::CharacterControllerComponent, VehicleOccupantComponent>(
            [&](world::EntityId Entity,
                world::TransformComponent& Transform,
                physics::CharacterControllerComponent& Character,
                VehicleOccupantComponent& Occlusion) {
                if (!Character.Enabled || !Occlusion.Enabled) {
                    return;
                }

                // Eject occupant cleanly if Ragdoll is active.
                const auto* Ragdoll = WorldRef.TryGet<physics::RagdollComponent>(Entity);
                if (Character.State == physics::CharacterMovementState::Ragdoll ||
                    (Ragdoll != nullptr && Ragdoll->IsPhysicsActive())) {
                    if (const world::EntityId LeftVehicle = WorldRef.Resolve(Occlusion.OccupiedVehicle);
                        LeftVehicle.IsValid()) {
                        if (auto* Vehicle = WorldRef.TryGet<physics::VehicleComponent>(LeftVehicle)) {
                            Vehicle->ThrottleInput = 0.0f;
                            Vehicle->BrakeInput = 0.0f;
                            Vehicle->SteerInput = 0.0f;
                            Vehicle->HandbrakeInput = true;
                            Vehicle->ParkingBrakeEngaged = true;
                        }
                        if (auto* VehicleGame = WorldRef.TryGet<VehicleGameplayComponent>(LeftVehicle)) {
                            if (WorldRef.Resolve(VehicleGame->Driver) == Entity) {
                                VehicleGame->Driver.Reset();
                                VehicleGame->HornActive = false;
                            }
                        }
                    }
                    Occlusion.OccupiedVehicle.Reset();
                    Occlusion.State = VehicleOccupantState::OnFoot;
                    Occlusion.StateTimerSec = 0.0f;
                    Character.InteractRequested = false;
                    Character.ExternalControlActive = false;
                    return;
                }

                const physics::CharacterTuningParams& CharacterTuning =
                    Physics.GetCharacterTuning().GetProfile(Character.TuningProfile);

                // 2a. Entering / Driving active vehicle occupancy.
                if (Occlusion.IsInVehicle()) {
                    const world::EntityId VehicleEntity = WorldRef.Resolve(Occlusion.OccupiedVehicle);
                    auto* Vehicle =
                        VehicleEntity.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(VehicleEntity) : nullptr;
                    const auto* VehicleTransform =
                        VehicleEntity.IsValid() ? WorldRef.TryGet<world::TransformComponent>(VehicleEntity) : nullptr;
                    if (Vehicle == nullptr || !Vehicle->Enabled || VehicleTransform == nullptr) {
                        const core::Vec3 PreviousForward =
                            core::SafeNormalizeQuat(Transform.Rotation) * core::Vec3{0.0f, 0.0f, 1.0f};
                        const f32 UprightYaw =
                            (PreviousForward.x * PreviousForward.x + PreviousForward.z * PreviousForward.z > 1e-6f)
                            ? std::atan2(PreviousForward.x, PreviousForward.z)
                            : 0.0f;
                        const core::Quat UprightRotation = glm::angleAxis(UprightYaw, core::Vec3{0.0f, 1.0f, 0.0f});
                        Transform.Rotation = UprightRotation;
                        Occlusion.OccupiedVehicle.Reset();
                        Occlusion.State = VehicleOccupantState::OnFoot;
                        Occlusion.StateTimerSec = 0.0f;
                        Character.InteractRequested = false;
                        Character.ExternalControlActive = false;
                        Character.Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                        Character.HorizontalSpeedMps = 0.0f;
                        Character.State = physics::CharacterMovementState::Falling;
                        Physics.TeleportCharacter(Entity, Transform.Position, UprightRotation, true);
                        return;
                    }

                    const VehicleGameplayTuningParams& VehicleGameTuning =
                        GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehicleEntity, *Vehicle));
                    const core::WorldPosition64 SeatWorldPosition = VehicleTransform->Position.Translated(
                        VehicleTransform->Rotation * VehicleGameTuning.DriverSeatLocalOffset
                    );
                    const core::Quat SeatWorldRotation = core::SafeNormalizeQuat(VehicleTransform->Rotation);

                    if (auto* VehicleGame = WorldRef.TryGet<VehicleGameplayComponent>(VehicleEntity)) {
                        VehicleGame->Driver = WorldRef.MakeRef(Entity);
                    }
                    Vehicle->ParkingBrakeEngaged = false;
                    Physics.ActivateBody(VehicleEntity);

                    Character.ExternalControlActive = true;
                    Character.State = physics::CharacterMovementState::ExternalControl;
                    Character.IsGrounded = false;
                    Character.HorizontalSpeedMps = 0.0f;

                    if (Occlusion.State == VehicleOccupantState::Entering) {
                        Character.InteractRequested = false;
                        Occlusion.StateTimerSec += DeltaSec;
                        const f32 Duration = std::max(0.01f, VehicleGameTuning.EnterTransitionDurationSec);
                        const f32 Alpha = std::clamp(Occlusion.StateTimerSec / Duration, 0.0f, 1.0f);
                        const core::DVec3 Offset =
                            SeatWorldPosition.OffsetFrom(Occlusion.TransitionStartPosition) * static_cast<f64>(Alpha);
                        Transform.Position = Occlusion.TransitionStartPosition.Translated(Offset);
                        Transform.Rotation = core::SlerpShortest(
                            core::SafeNormalizeQuat(Occlusion.TransitionStartRotation),
                            core::SafeNormalizeQuat(SeatWorldRotation),
                            Alpha
                        );
                        if (Alpha >= 1.0f) {
                            Occlusion.State = VehicleOccupantState::Driving;
                            Occlusion.StateTimerSec = 0.0f;
                        }
                    } else {
                        Transform.Position = SeatWorldPosition;
                        Transform.Rotation = SeatWorldRotation;

                        if (Character.InteractRequested &&
                            Vehicle->SpeedKmh <= VehicleGameTuning.MaxSafeExitVehicleSpeedKmh) {
                            Character.InteractRequested = false;
                            const core::WorldPosition64 SafeExitPosition = FindSafeVehicleExitPosition(
                                Physics,
                                Entity,
                                VehicleEntity,
                                VehicleTransform->Position,
                                VehicleTransform->Rotation,
                                VehicleGameTuning,
                                CharacterTuning
                            );
                            const core::Vec3 VehicleForward = VehicleTransform->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                            const f32 ExitYaw = std::atan2(VehicleForward.x, VehicleForward.z);
                            const core::Quat UprightRotation = glm::angleAxis(ExitYaw, core::Vec3{0.0f, 1.0f, 0.0f});

                            if (auto* VehicleGame = WorldRef.TryGet<VehicleGameplayComponent>(VehicleEntity)) {
                                VehicleGame->Driver.Reset();
                                VehicleGame->HornActive = false;
                            }
                            Vehicle->ThrottleInput = 0.0f;
                            Vehicle->BrakeInput = 0.0f;
                            Vehicle->SteerInput = 0.0f;
                            Vehicle->HandbrakeInput = true;
                            Vehicle->ParkingBrakeEngaged = true;

                            Transform.Position = SafeExitPosition;
                            Transform.Rotation = UprightRotation;
                            Physics.TeleportCharacter(Entity, SafeExitPosition, UprightRotation, true);

                            // OccupiedVehicle stays set while Exiting: the exit timing comes from its profile.
                            Occlusion.State = VehicleOccupantState::Exiting;
                            Occlusion.StateTimerSec = 0.0f;
                            Character.ExternalControlActive = false;
                            Character.State = physics::CharacterMovementState::Grounded;
                            Character.Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                            Character.HorizontalSpeedMps = 0.0f;
                            return;
                        }
                        Character.InteractRequested = false;
                    }
                    if (const auto* VehicleRigidBody = WorldRef.TryGet<physics::RigidBodyComponent>(VehicleEntity)) {
                        Character.Velocity = VehicleRigidBody->LinearVelocity;
                    }
                    return;
                }

                // 2b. Complete Exiting transition timer.
                if (Occlusion.State == VehicleOccupantState::Exiting) {
                    Character.InteractRequested = false;
                    Occlusion.StateTimerSec += DeltaSec;
                    const world::EntityId LeftVehicle = WorldRef.Resolve(Occlusion.OccupiedVehicle);
                    const auto* LeftVehicleComponent =
                        LeftVehicle.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(LeftVehicle) : nullptr;
                    const VehicleGameplayTuningParams& ExitTuning = (LeftVehicleComponent != nullptr)
                        ? GameplayTuning.GetProfile(
                              ResolveVehicleGameplayProfile(WorldRef, LeftVehicle, *LeftVehicleComponent)
                          )
                        : GameplayTuning.GetProfile(GameplayTuning.GetDefaultProfileName());
                    const f32 Duration = std::max(0.01f, ExitTuning.ExitTransitionDurationSec);
                    if (Occlusion.StateTimerSec >= Duration) {
                        Occlusion.State = VehicleOccupantState::OnFoot;
                        Occlusion.StateTimerSec = 0.0f;
                        Occlusion.OccupiedVehicle.Reset();
                    }
                    return;
                }

                // 2c. On-Foot InteractRequested -> Enter closest unoccupied vehicle within radius.
                if (Character.InteractRequested) {
                    Character.InteractRequested = false;

                    // Each vehicle's own gameplay profile sets how close the character must be to enter it.
                    f64 BestDistanceSquared = std::numeric_limits<f64>::max();
                    world::EntityId BestVehicle{};

                    WorldRef.EachDeterministic<world::TransformComponent, physics::VehicleComponent>(
                        [&](world::EntityId VehicleEntity,
                            const world::TransformComponent& VehicleTransform,
                            const physics::VehicleComponent& CandidateVehicle) {
                            if (!CandidateVehicle.Enabled) {
                                return;
                            }
                            if (const auto* VehicleGame = WorldRef.TryGet<VehicleGameplayComponent>(VehicleEntity)) {
                                if (const world::EntityId DriverEntity = WorldRef.Resolve(VehicleGame->Driver);
                                    DriverEntity.IsValid()) {
                                    if (const auto* ExistingOcclusion =
                                            WorldRef.TryGet<VehicleOccupantComponent>(DriverEntity);
                                        ExistingOcclusion != nullptr && ExistingOcclusion->Enabled &&
                                        ExistingOcclusion->IsInVehicle() &&
                                        WorldRef.Resolve(ExistingOcclusion->OccupiedVehicle) == VehicleEntity) {
                                        return;
                                    }
                                }
                            }
                            const f64 EnterRadius = static_cast<f64>(
                                GameplayTuning
                                    .GetProfile(
                                        ResolveVehicleGameplayProfile(WorldRef, VehicleEntity, CandidateVehicle)
                                    )
                                    .EnterVehicleMaxRadiusM
                            );
                            const f64 DistanceSquared = VehicleTransform.Position.DistanceSquaredTo(Transform.Position);
                            if (DistanceSquared <= EnterRadius * EnterRadius &&
                                DistanceSquared <= BestDistanceSquared) {
                                BestDistanceSquared = DistanceSquared;
                                BestVehicle = VehicleEntity;
                            }
                        }
                    );

                    if (BestVehicle.IsValid()) {
                        if (auto* ClaimedVehicle = WorldRef.TryGet<physics::VehicleComponent>(BestVehicle)) {
                            ClaimedVehicle->ParkingBrakeEngaged = false;
                            ClaimedVehicle->HandbrakeInput = false;
                        }
                        if (auto* ClaimedGame = WorldRef.TryGet<VehicleGameplayComponent>(BestVehicle)) {
                            ClaimedGame->Driver = WorldRef.MakeRef(Entity);
                        }
                        Occlusion.OccupiedVehicle = WorldRef.MakeRef(BestVehicle);
                        Occlusion.TransitionStartPosition = Transform.Position;
                        Occlusion.TransitionStartRotation = core::SafeNormalizeQuat(Transform.Rotation);
                        Occlusion.State = VehicleOccupantState::Entering;
                        Occlusion.StateTimerSec = 0.0f;
                        Character.ExternalControlActive = true;
                        Character.State = physics::CharacterMovementState::ExternalControl;
                        Character.Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                        Character.HorizontalSpeedMps = 0.0f;
                    }
                }
            }
        );

    // 3. Apply content-layer GTA-style arcade responsiveness, speed ceiling & yaw stability assists.
    WorldRef.EachDeterministic<world::TransformComponent, physics::VehicleComponent>(
        [&](world::EntityId VehicleEntity,
            const world::TransformComponent& VehicleTransform,
            physics::VehicleComponent& Vehicle) {
            if (!Vehicle.Enabled) {
                return;
            }
            const auto* VehicleGame = WorldRef.TryGet<VehicleGameplayComponent>(VehicleEntity);
            if (VehicleGame != nullptr && (!VehicleGame->Enabled || !VehicleGame->EnableArcadeAssist)) {
                return;
            }
            const VehicleGameplayTuningParams& Assist =
                GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehicleEntity, Vehicle));
            const physics::VehicleTuningParams& PhysicsTuning =
                Physics.GetVehicleTuning().GetProfile(Vehicle.TuningProfile);

            const f32 RawThrottle = std::clamp(Vehicle.ThrottleInput, 0.0f, 1.0f);
            const f32 RawBrake = std::clamp(Vehicle.BrakeInput, 0.0f, 1.0f);
            const f32 ReverseThresholdMps = std::max(0.2f, PhysicsTuning.ReverseTransitionSpeedMps);

            // Smooth top-speed drivetrain ceiling.
            if (RawThrottle > 0.01f && Vehicle.ForwardSpeedMps * 3.6f >= Assist.TopSpeedKmh) {
                Vehicle.ThrottleInput = 0.0f;
            } else if (
                RawBrake > 0.01f && RawThrottle <= 0.01f && Vehicle.ForwardSpeedMps <= ReverseThresholdMps &&
                -Vehicle.ForwardSpeedMps * 3.6f >= Assist.ReverseTopSpeedKmh
            ) {
                Vehicle.BrakeInput = 0.0f;
            }

            if (Vehicle.GroundedWheelCount == 0u || !Physics.IsBodyActive(VehicleEntity)) {
                return;
            }

            f32 AverageSurfaceGrip = 0.0f;
            u32 GroundedWheels = 0u;
            for (u32 WheelIndex = 0u; WheelIndex < 4u; ++WheelIndex) {
                if (Vehicle.Wheels[WheelIndex].Grounded) {
                    ++GroundedWheels;
                    AverageSurfaceGrip +=
                        Physics.GetSurfaces().Get(Vehicle.Wheels[WheelIndex].ContactSurface).TireGripMultiplier;
                }
            }
            if (GroundedWheels == 0u) {
                return;
            }
            AverageSurfaceGrip /= static_cast<f32>(GroundedWheels);
            const f32 GroundedRatio = static_cast<f32>(GroundedWheels) * 0.25f;
            const f32 TractionScale = GroundedRatio * std::clamp(AverageSurfaceGrip, 0.10f, 2.0f);
            const f32 ChassisMass = std::max(50.0f, PhysicsTuning.ChassisMassKg);

            const core::Quat Rotation = core::SafeNormalizeQuat(VehicleTransform.Rotation);
            const core::Vec3 WorldForward = Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
            const core::Vec3 WorldUp = Rotation * core::Vec3{0.0f, 1.0f, 0.0f};
            const core::Vec3 WorldRight = glm::cross(WorldForward, WorldUp);
            const core::Vec3 LinearVelocity = Physics.GetLinearVelocity(VehicleEntity);
            const f32 ForwardMps = glm::dot(LinearVelocity, WorldForward);
            const core::Vec3 PlanarVelocity = LinearVelocity - WorldUp * glm::dot(LinearVelocity, WorldUp);
            const f32 PlanarSpeed = glm::length(PlanarVelocity);

            f32 ForwardCommand = 0.0f;
            f32 BrakeCommand = 0.0f;
            if (RawThrottle > 0.01f && RawBrake <= 0.01f) {
                if (ForwardMps < -ReverseThresholdMps) {
                    BrakeCommand = RawThrottle;
                } else {
                    ForwardCommand = RawThrottle;
                }
            } else if (RawBrake > 0.01f && RawThrottle <= 0.01f) {
                if (ForwardMps > ReverseThresholdMps || Vehicle.HandbrakeInput) {
                    BrakeCommand = RawBrake;
                } else {
                    ForwardCommand = -RawBrake;
                }
            }

            // 3a. Low/mid-speed launch & reverse assist tapering smoothly to 0 at TopSpeedKmh.
            if (ForwardCommand > 0.01f && Assist.ArcadeDriveAccelerationMps2 > 0.0f) {
                const f32 TopMps = std::max(2.0f, Assist.TopSpeedKmh / 3.6f);
                const f32 Envelope = std::clamp(1.0f - std::max(0.0f, ForwardMps) / TopMps, 0.0f, 1.0f);
                Physics.AddForce(
                    VehicleEntity,
                    WorldForward *
                        (ChassisMass * Assist.ArcadeDriveAccelerationMps2 * ForwardCommand * Envelope * TractionScale),
                    false
                );
            } else if (ForwardCommand < -0.01f && Assist.ArcadeDriveAccelerationMps2 > 0.0f) {
                const f32 ReverseTopMps = std::max(2.0f, Assist.ReverseTopSpeedKmh / 3.6f);
                const f32 Envelope = std::clamp(1.0f - std::max(0.0f, -ForwardMps) / ReverseTopMps, 0.0f, 1.0f);
                Physics.AddForce(
                    VehicleEntity,
                    WorldForward *
                        (ChassisMass * Assist.ArcadeDriveAccelerationMps2 * 0.85f * ForwardCommand * Envelope *
                         TractionScale),
                    false
                );
            }

            // 3b. Service braking & natural coasting deceleration.
            if (BrakeCommand > 0.01f && RawThrottle <= 0.01f && !Vehicle.ParkingBrakeEngaged && PlanarSpeed > 0.05f &&
                Assist.ArcadeBrakeDecelerationMps2 > 0.0f) {
                const core::Vec3 PlanarDirection = PlanarVelocity / PlanarSpeed;
                const f32 DecelerationAcceleration =
                    std::min(PlanarSpeed / DeltaSec, Assist.ArcadeBrakeDecelerationMps2 * BrakeCommand * TractionScale);
                Physics.AddForce(
                    VehicleEntity,
                    -PlanarDirection * (ChassisMass * DecelerationAcceleration * 0.55f),
                    false
                );
            } else if (
                RawThrottle <= 0.01f && RawBrake <= 0.01f && !Vehicle.HandbrakeInput && PlanarSpeed > 0.08f &&
                Assist.CoastDecelerationMps2 > 0.0f
            ) {
                const core::Vec3 PlanarDirection = PlanarVelocity / PlanarSpeed;
                const f32 CoastAcceleration =
                    std::min(PlanarSpeed / DeltaSec, Assist.CoastDecelerationMps2 * TractionScale);
                Physics.AddForce(VehicleEntity, -PlanarDirection * (ChassisMass * CoastAcceleration), false);
            }

            // 3c. Lateral grip damping & cornering/straightening yaw assist (suspended during handbrake drift).
            if (GroundedWheels >= 2u && !Vehicle.HandbrakeInput) {
                if (Assist.ArcadeLateralGripDamping > 0.0f) {
                    const f32 LateralMps = glm::dot(LinearVelocity, WorldRight);
                    if (std::abs(LateralMps) > 0.05f) {
                        const f32 MaxLateralAcceleration = std::abs(LateralMps) / DeltaSec;
                        const f32 LateralDampAcceleration = std::clamp(
                            LateralMps * Assist.ArcadeLateralGripDamping * TractionScale,
                            -MaxLateralAcceleration,
                            MaxLateralAcceleration
                        );
                        Physics.AddForce(VehicleEntity, -WorldRight * (ChassisMass * LateralDampAcceleration), false);
                    }
                }

                const core::Vec3 AngularVelocity = Physics.GetAngularVelocity(VehicleEntity);
                const f32 CurrentYawRad = glm::dot(AngularVelocity, WorldUp);
                const f32 DesiredSteer = std::clamp(Vehicle.SteerInput, -1.0f, 1.0f) * Vehicle.EffectiveSteerScale;
                if (std::abs(Vehicle.CurrentSteerInput) > 0.02f && std::abs(ForwardMps) > 0.5f &&
                    Assist.ArcadeTurnAssist > 0.0f) {
                    const f32 SignedSpeedScale = std::clamp(ForwardMps / 8.0f, -1.0f, 1.0f);
                    const f32 DesiredYawRad = -Vehicle.CurrentSteerInput * SignedSpeedScale *
                        core::ToRadians(PhysicsTuning.MaxSteerAngleDeg).Value * 1.25f * Vehicle.EffectiveSteerScale;
                    const f32 YawError = DesiredYawRad - CurrentYawRad;
                    if (YawError * DesiredYawRad > 0.0f) {
                        const f32 TurnAlpha =
                            std::clamp(Assist.ArcadeTurnAssist * TractionScale * DeltaSec, 0.0f, 0.35f);
                        Physics.SetAngularVelocity(VehicleEntity, AngularVelocity + WorldUp * (YawError * TurnAlpha));
                    }
                } else if (
                    std::abs(DesiredSteer) <= 0.02f && Assist.YawStabilityDamping > 0.0f &&
                    std::abs(CurrentYawRad) > 1e-4f
                ) {
                    const f32 NewYawRad =
                        CurrentYawRad * std::exp(-Assist.YawStabilityDamping * TractionScale * DeltaSec);
                    Physics.SetAngularVelocity(VehicleEntity, AngularVelocity + WorldUp * (NewYawRad - CurrentYawRad));
                }
            }
        }
    );
}

void VehicleSandboxModule::HandleRagdollImpactStage(
    gameplay::GameModuleContext& Context,
    const gameplay::GameStepInfo& /*Step*/
) {
    world::World& WorldRef = *Context.ActiveWorld;
    const gameplay::GamePhysics& Physics = Context.Physics;

    // Knockdown rules for one pedestrian, or nullptr when it cannot be knocked down right now.
    const auto FindImpactRules = [&](world::EntityId Entity,
                                     const physics::RagdollComponent& Ragdoll) -> const PedestrianImpactTuningParams* {
        const auto* Impact = WorldRef.TryGet<PedestrianImpactComponent>(Entity);
        if (Impact == nullptr || !Impact->Enabled || !Ragdoll.Enabled || Ragdoll.IsPhysicsActive() ||
            Ragdoll.TriggerRequested) {
            return nullptr;
        }
        return &ImpactTuning.GetProfile(
            Impact->ImpactTuningProfile.empty() ? std::string_view{Ragdoll.TuningProfile}
                                                : std::string_view{Impact->ImpactTuningProfile}
        );
    };

    // 1. High-speed vehicle chassis OBB vs standing pedestrian capsule.
    WorldRef.EachDeterministic<world::TransformComponent, physics::RagdollComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Transform, physics::RagdollComponent& Ragdoll) {
            const PedestrianImpactTuningParams* Rules = FindImpactRules(Entity, Ragdoll);
            if (Rules == nullptr) {
                return;
            }
            const auto* Occlusion = WorldRef.TryGet<VehicleOccupantComponent>(Entity);
            if (Occlusion != nullptr && Occlusion->IsInVehicle()) {
                return;
            }
            const auto* SelfCharacter = WorldRef.TryGet<physics::CharacterControllerComponent>(Entity);
            const physics::RagdollTuningParams& RagdollTuning =
                Physics.GetRagdollTuning().GetProfile(Ragdoll.TuningProfile);
            const f32 SpeedThreshold = std::max(0.5f, Rules->ImpactSpeedThresholdMps);
            const f32 ImpulseThreshold = std::max(10.0f, Rules->ImpactImpulseThresholdNs);
            const f32 RagdollMassKg = std::max(10.0f, RagdollTuning.TotalMassKg);

            const physics::CharacterTuningParams& CharacterTuning = Physics.GetCharacterTuning().GetProfile(
                (SelfCharacter != nullptr) ? SelfCharacter->TuningProfile : std::string_view{"default"}
            );
            const f32 CharacterRadius = std::max(0.15f, CharacterTuning.CapsuleRadiusM + 0.07f);
            const f32 CharacterHalfH =
                std::max(0.40f, CharacterTuning.StandingCapsuleHalfHeightM + CharacterTuning.CapsuleRadiusM);
            const core::WorldPosition64 CharacterCenter =
                Transform.Position.Translated(core::Vec3{0.0f, CharacterHalfH, 0.0f});

            WorldRef.EachDeterministic<world::TransformComponent, physics::VehicleComponent>(
                [&](world::EntityId VehicleEntity,
                    const world::TransformComponent& VehicleTransform,
                    const physics::VehicleComponent& Vehicle) {
                    if (Ragdoll.TriggerRequested || !Vehicle.Enabled || VehicleEntity == Entity) {
                        return;
                    }
                    const f32 VehicleSpeedMps = std::abs(Vehicle.SpeedKmh) / 3.6f;
                    if (VehicleSpeedMps < SpeedThreshold) {
                        return;
                    }
                    const physics::VehicleTuningParams& VehicleTuning =
                        Physics.GetVehicleTuning().GetProfile(Vehicle.TuningProfile);
                    const core::WorldPosition64 BoxCenter = VehicleTransform.Position.Translated(
                        VehicleTransform.Rotation * VehicleTuning.ChassisShapeLocalOffset
                    );
                    const core::DVec3 RelativeD = CharacterCenter.OffsetFrom(BoxCenter);
                    const core::Vec3 RelativeLocal = glm::inverse(VehicleTransform.Rotation) *
                        core::Vec3{
                            static_cast<f32>(RelativeD.x),
                            static_cast<f32>(RelativeD.y),
                            static_cast<f32>(RelativeD.z)
                        };
                    const core::Vec3 Expanded =
                        VehicleTuning.ChassisHalfExtents + core::Vec3{CharacterRadius, CharacterHalfH, CharacterRadius};
                    if (std::abs(RelativeLocal.x) <= Expanded.x && std::abs(RelativeLocal.y) <= Expanded.y &&
                        std::abs(RelativeLocal.z) <= Expanded.z) {
                        core::Vec3 LaunchDirection = VehicleTransform.Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                        if (Vehicle.ForwardSpeedMps < 0.0f) {
                            LaunchDirection = -LaunchDirection;
                        }
                        const f32 EstimatedImpulse = RagdollMassKg * VehicleSpeedMps;
                        if (EstimatedImpulse >= ImpulseThreshold || VehicleSpeedMps >= SpeedThreshold) {
                            Ragdoll.PendingImpulseNs =
                                LaunchDirection * (EstimatedImpulse * Rules->VehicleHitLaunchScale) +
                                core::Vec3{0.0f, EstimatedImpulse * Rules->VehicleHitUpwardScale, 0.0f};
                            Ragdoll.TriggerRequested = true;
                        }
                    }
                }
            );
        }
    );

    // 2. Any hard solver contact from the last physics step (other pedestrians, props, walls).
    const auto LastContacts = Physics.GetLastStepContacts();
    WorldRef.EachDeterministic<world::TransformComponent, physics::RagdollComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& /*Transform*/,
            physics::RagdollComponent& Ragdoll) {
            const PedestrianImpactTuningParams* Rules = FindImpactRules(Entity, Ragdoll);
            if (Rules == nullptr) {
                return;
            }
            const physics::RagdollTuningParams& RagdollTuning =
                Physics.GetRagdollTuning().GetProfile(Ragdoll.TuningProfile);
            const f32 SpeedThreshold = std::max(0.5f, Rules->ImpactSpeedThresholdMps);
            const f32 ImpulseThreshold = std::max(10.0f, Rules->ImpactImpulseThresholdNs);
            const f32 RagdollMassKg = std::max(10.0f, RagdollTuning.TotalMassKg);
            for (const physics::CollisionContactEvent& Ev : LastContacts) {
                if (Ev.IsTriggerOverlap || (Ev.EntityA != Entity && Ev.EntityB != Entity)) {
                    continue;
                }
                if (Ev.RelativeSpeed >= SpeedThreshold || Ev.NormalImpulse >= ImpulseThreshold) {
                    const core::Vec3 PushDirection = (Ev.EntityA == Entity) ? -Ev.WorldNormal : Ev.WorldNormal;
                    Ragdoll.PendingImpulseNs =
                        PushDirection * std::max(Ev.NormalImpulse, RagdollMassKg * Ev.RelativeSpeed) +
                        core::Vec3{0.0f, Rules->ContactUpwardPopImpulseNs, 0.0f};
                    Ragdoll.TriggerRequested = true;
                    break;
                }
            }
        }
    );
}

void VehicleSandboxModule::HandlePostPhysicsStage(
    gameplay::GameModuleContext& Context,
    const gameplay::GameStepInfo& /*Step*/
) {
    world::World& WorldRef = *Context.ActiveWorld;

    // 1. Pin Driving characters to their vehicle's latest post-physics seat Transform.
    WorldRef
        .EachDeterministic<world::TransformComponent, physics::CharacterControllerComponent, VehicleOccupantComponent>(
            [&](world::EntityId /*Entity*/,
                world::TransformComponent& Transform,
                physics::CharacterControllerComponent& Character,
                const VehicleOccupantComponent& Occlusion) {
                if (!Character.Enabled || !Occlusion.Enabled || Occlusion.State != VehicleOccupantState::Driving) {
                    return;
                }
                const world::EntityId VehicleEntity = WorldRef.Resolve(Occlusion.OccupiedVehicle);
                if (!VehicleEntity.IsValid()) {
                    return;
                }
                const auto* VehicleTransform = WorldRef.TryGet<world::TransformComponent>(VehicleEntity);
                const auto* Vehicle = WorldRef.TryGet<physics::VehicleComponent>(VehicleEntity);
                if (VehicleTransform == nullptr || Vehicle == nullptr) {
                    return;
                }
                const VehicleGameplayTuningParams& VehicleGameTuning =
                    GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehicleEntity, *Vehicle));
                Transform.Position = VehicleTransform->Position.Translated(
                    VehicleTransform->Rotation * VehicleGameTuning.DriverSeatLocalOffset
                );
                Transform.Rotation = core::SafeNormalizeQuat(VehicleTransform->Rotation);
                if (const auto* VehicleRigidBody = WorldRef.TryGet<physics::RigidBodyComponent>(VehicleEntity)) {
                    Character.Velocity = VehicleRigidBody->LinearVelocity;
                }
            }
        );

    // 2. Switch ThirdPersonCamera Focus & TuningProfile ("default" <-> "vehicle") cleanly.
    WorldRef.EachDeterministic<runtime::ThirdPersonCameraComponent>([&](world::EntityId /*CameraEntity*/,
                                                                        runtime::ThirdPersonCameraComponent& Rig) {
        if (!Rig.Enabled) {
            return;
        }
        const world::EntityId Target = WorldRef.Resolve(Rig.Target);
        if (!Target.IsValid()) {
            return;
        }
        const auto* Occlusion = WorldRef.TryGet<VehicleOccupantComponent>(Target);
        const world::EntityId OccupiedVehicle = (Occlusion != nullptr && Occlusion->Enabled && Occlusion->IsInVehicle())
            ? WorldRef.Resolve(Occlusion->OccupiedVehicle)
            : world::EntityId{};
        if (OccupiedVehicle.IsValid()) {
            Rig.Focus = WorldRef.MakeRef(OccupiedVehicle);
            Rig.TuningProfile = "vehicle";
        } else if (WorldRef.TryGet<physics::VehicleComponent>(Target) != nullptr) {
            Rig.Focus = WorldRef.MakeRef(Target);
            Rig.TuningProfile = "vehicle";
        } else {
            Rig.Focus.Reset();
            if (Rig.TuningProfile == "vehicle") {
                Rig.TuningProfile = "default";
            }
        }
    });

    // 3. Synchronize InputActionMap active context for next tick's evaluation.
    SyncInputContextForPlayer(WorldRef, Context.InputContexts);
}

void VehicleSandboxModule::HandlePreAnimationStage(
    gameplay::GameModuleContext& Context,
    const gameplay::GameStepInfo& /*Step*/
) {
    world::World& WorldRef = *Context.ActiveWorld;

    // Drive seated custom animation state ("SitDriving") and steering-wheel Hand IK targets.
    WorldRef.EachDeterministic<VehicleOccupantComponent>([&](world::EntityId Entity,
                                                             const VehicleOccupantComponent& Occlusion) {
        if (!Occlusion.Enabled) {
            return;
        }
        auto* Animator = WorldRef.TryGet<anim::AnimatorComponent>(Entity);
        auto* Hand = WorldRef.TryGet<anim::HandIkComponent>(Entity);

        if (Occlusion.IsInVehicle()) {
            if (Animator != nullptr) {
                Animator->LocomotionState = anim::LocomotionAnimationState::CustomState;
                Animator->CustomStateName = "SitDriving";
            }
            if (Hand != nullptr && Hand->Enabled) {
                const world::EntityId VehicleEntity = (Occlusion.State == VehicleOccupantState::Driving)
                    ? WorldRef.Resolve(Occlusion.OccupiedVehicle)
                    : world::EntityId{};
                const auto* Vehicle =
                    VehicleEntity.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(VehicleEntity) : nullptr;
                if (Vehicle != nullptr) {
                    const f32 SteerInput = Vehicle->CurrentSteerInput;
                    const VehicleGameplayTuningParams& VehicleGameTuning =
                        GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehicleEntity, *Vehicle));
                    const core::Vec3 WheelCenterModel = VehicleGameTuning.SteeringWheelLocalCenter;
                    const f32 WheelRadius = VehicleGameTuning.SteeringWheelRadiusM;
                    const f32 WheelAngle =
                        -SteerInput * core::ToRadians(VehicleGameTuning.SteeringWheelMaxSpinDeg).Value;
                    const core::Quat WheelTilt = glm::angleAxis(
                        core::ToRadians(VehicleGameTuning.SteeringWheelTiltDeg).Value,
                        core::Vec3{1.0f, 0.0f, 0.0f}
                    );
                    const core::Quat WheelSpin = glm::angleAxis(WheelAngle, core::Vec3{0.0f, 0.0f, 1.0f});
                    const core::Quat WheelFrame = WheelTilt * WheelSpin;
                    Hand->LeftTargetModel = WheelCenterModel + (WheelFrame * core::Vec3{WheelRadius, 0.03f, 0.0f});
                    Hand->RightTargetModel = WheelCenterModel + (WheelFrame * core::Vec3{-WheelRadius, 0.03f, 0.0f});
                    Hand->Weight = 1.0f;
                } else {
                    Hand->Weight = 0.0f;
                }
            }
        } else if (Hand != nullptr && Hand->Enabled && Hand->Weight > 0.0f) {
            Hand->Weight = 0.0f;
        }
    });
}

void VehicleSandboxModule::OnShutdown(gameplay::GameModuleContext& Context) {
    if (Context.TuningRegistry != nullptr) {
        (void)Context.TuningRegistry->UnregisterDomain("vehicle_gameplay");
    }
}

nlohmann::json VehicleSandboxModule::Inspect(const gameplay::GameModuleContext& Context) const {
    nlohmann::json Json = nlohmann::json::object();
    if (Context.ActiveWorld == nullptr) {
        return Json;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const auto NameOf = [&WorldRef](world::EntityId Entity) {
        const auto* EntityName =
            Entity.IsValid() && WorldRef.IsAlive(Entity) ? WorldRef.TryGet<world::NameComponent>(Entity) : nullptr;
        return EntityName != nullptr ? EntityName->Name : std::string{};
    };

    nlohmann::json Player = nullptr;
    WorldRef.EachDeterministic<physics::CharacterControllerComponent, VehicleOccupantComponent>(
        [&](world::EntityId Entity,
            const physics::CharacterControllerComponent& Character,
            const VehicleOccupantComponent& Occlusion) {
            if (!Player.is_null() || !Character.Enabled || !Character.PlayerControlled || !Occlusion.Enabled) {
                return;
            }
            Player = nlohmann::json{
                {"name", NameOf(Entity)},
                {"state", VehicleOccupantStateToString(Occlusion.State)},
                {"in_vehicle", Occlusion.IsInVehicle()},
                {"vehicle", NameOf(WorldRef.Resolve(Occlusion.OccupiedVehicle))},
                {"state_timer_sec", Occlusion.StateTimerSec},
            };
        }
    );

    nlohmann::json Vehicles = nlohmann::json::array();
    WorldRef.EachDeterministic<physics::VehicleComponent, VehicleGameplayComponent>(
        [&](world::EntityId Entity,
            const physics::VehicleComponent& Vehicle,
            const VehicleGameplayComponent& Gameplay) {
            Vehicles.push_back({
                {"name", NameOf(Entity)},
                {"speed_kmh", Vehicle.SpeedKmh},
                {"driver", NameOf(WorldRef.Resolve(Gameplay.Driver))},
                {"horn_active", Gameplay.HornActive},
            });
        }
    );

    u32 Pedestrians = 0;
    u32 KnockedDown = 0;
    WorldRef.EachDeterministic<physics::RagdollComponent, PedestrianImpactComponent>(
        [&](world::EntityId /*Entity*/,
            const physics::RagdollComponent& Ragdoll,
            const PedestrianImpactComponent& Impact) {
            if (!Impact.Enabled) {
                return;
            }
            ++Pedestrians;
            if (Ragdoll.IsPhysicsActive() || Ragdoll.IsRecovering()) {
                ++KnockedDown;
            }
        }
    );

    Json["player"] = std::move(Player);
    Json["vehicles"] = std::move(Vehicles);
    Json["pedestrians"] = {{"total", Pedestrians}, {"knocked_down", KnockedDown}};
    Json["input_context"] = Context.InputContexts.GetActiveContext();
    return Json;
}

}  // namespace plana::games::vehicle_sandbox
