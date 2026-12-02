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

#include "plana/anim/AnimComponents.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/runtime/CameraRigSystem.h"
#include "plana/world/Components.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

namespace plana::games::vehicle_sandbox {

namespace {

[[nodiscard]] core::Quat SafeNormalizeQuat(const core::Quat& Q) noexcept {
    const f32 LenSq = glm::dot(Q, Q);
    if (LenSq <= 1e-12f || !std::isfinite(LenSq)) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    return glm::normalize(Q);
}

[[nodiscard]] core::Quat ShortestArcSlerp(const core::Quat& Qa, const core::Quat& Qb, f32 Alpha) noexcept {
    const f32 Clamped = std::clamp(Alpha, 0.0f, 1.0f);
    const core::Quat NormA = SafeNormalizeQuat(Qa);
    const core::Quat NormB = SafeNormalizeQuat(Qb);
    const core::Quat SafeB = (glm::dot(NormA, NormB) < 0.0f) ? -NormB : NormB;
    return SafeNormalizeQuat(glm::slerp(NormA, SafeB, Clamped));
}

[[nodiscard]] core::WorldPos64 FindSafeVehicleExitPosition(
    const physics::PhysicsWorld& PhysWorld,
    world::EntityId CharEntity,
    world::EntityId VehEntity,
    const core::WorldPos64& VehPos,
    const core::Quat& VehRot,
    const VehicleGameplayTuningParams& VehGameplay,
    const physics::CharacterTuningParams& CharTuning
) {
    const f32 TotalHalfHeight = CharTuning.StandingCapsuleHalfHeightM + CharTuning.CapsuleRadiusM;
    const core::WorldPos64 SweepOrigin = VehPos.Translated(VehRot * core::Vec3{0.0f, TotalHalfHeight + 0.35f, 0.0f});

    const std::array<core::Vec3, 3> Candidates = {{
        VehGameplay.LeftExitLocalOffset,
        VehGameplay.RightExitLocalOffset,
        VehGameplay.TopExitLocalOffset,
    }};

    const u32 ObstacleMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld) |
        physics::LayerBit(physics::PhysicsLayer::DynamicProp) |
        physics::LayerBit(physics::PhysicsLayer::VehicleChassis);

    for (usize Idx = 0; Idx < Candidates.size(); ++Idx) {
        const core::WorldPos64 FootCandidate = VehPos.Translated(VehRot * Candidates[Idx]);
        const core::WorldPos64 CapsuleCenterCandidate =
            FootCandidate.Translated(core::Vec3{0.0f, TotalHalfHeight + 0.05f, 0.0f});

        physics::CapsuleSweepQuery Sweep{};
        Sweep.Start = SweepOrigin;
        Sweep.End = CapsuleCenterCandidate;
        Sweep.Radius = CharTuning.CapsuleRadiusM * 0.92f;
        Sweep.HalfHeight = CharTuning.StandingCapsuleHalfHeightM * 0.90f;
        Sweep.LayerMask = ObstacleMask;
        Sweep.IgnoreEntity1 = VehEntity;
        Sweep.IgnoreEntity2 = CharEntity;

        const physics::SweepHit Hit = PhysWorld.SweepCapsuleClosest(Sweep);
        if (!Hit.Hit || Idx + 1u == Candidates.size()) {
            physics::RaycastQuery FloorRay{};
            FloorRay.Origin = FootCandidate.Translated(core::Vec3{0.0f, 1.10f, 0.0f});
            FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
            FloorRay.MaxDistance = 2.40;
            FloorRay.LayerMask = ObstacleMask;
            FloorRay.IgnoreEntity1 = VehEntity;
            FloorRay.IgnoreEntity2 = CharEntity;
            const physics::RaycastHit FloorHit = PhysWorld.RaycastClosest(FloorRay);
            if (FloorHit.Hit && Idx + 1u < Candidates.size()) {
                return FloorHit.Position.Translated(core::Vec3{0.0f, 0.02f, 0.0f});
            }
            return FootCandidate;
        }
    }

    return VehPos.Translated(VehRot * VehGameplay.TopExitLocalOffset);
}

[[nodiscard]] std::string_view ResolveVehicleGameplayProfile(
    const world::World& ActiveWorld,
    world::EntityId VehEntity,
    const physics::VehicleComponent& Veh
) {
    if (const auto* VehGame = ActiveWorld.TryGet<VehicleGameplayComponent>(VehEntity);
        VehGame != nullptr && !VehGame->GameplayTuningProfile.empty()) {
        return VehGame->GameplayTuningProfile;
    }
    return Veh.TuningProfile;
}

}  // namespace

void VehicleSandboxModule::OnRegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<VehicleOccupantComponent>();
    TargetWorld.RegisterComponent<VehicleGameplayComponent>();
    TargetWorld.RegisterComponent<PedestrianImpactComponent>();
}

void VehicleSandboxModule::RegisterVehicleInputContext(platform::InputActionMap& InputActions) const {
    if (InputActions.HasContext("Vehicle")) {
        return;
    }

    platform::InputContextBindings VehicleCtx{};
    VehicleCtx.BlocksGameplayContexts = false;
    VehicleCtx.EvaluateMoveVector = false;
    VehicleCtx.Actions["interact"] = {platform::InputButton::Interact};
    VehicleCtx.Actions["camera_toggle"] = {platform::InputButton::CameraToggle};
    VehicleCtx.Actions["handbrake"] = {platform::InputButton::Jump, platform::InputButton::AuxAction1};
    VehicleCtx.Actions["horn"] = {platform::InputButton::AuxAction2};
    VehicleCtx.Actions["shift_up"] = {platform::InputButton::AuxAction3};
    VehicleCtx.Actions["shift_down"] = {platform::InputButton::AuxAction4};

    platform::InputAxisBinding ThrottleAxis{};
    ThrottleAxis.PositiveButton = platform::InputButton::MoveForward;
    ThrottleAxis.UseRightTrigger = true;
    ThrottleAxis.MinValue = 0.0f;
    ThrottleAxis.MaxValue = 1.0f;
    VehicleCtx.Axes["throttle"] = ThrottleAxis;

    platform::InputAxisBinding BrakeAxis{};
    BrakeAxis.PositiveButton = platform::InputButton::MoveBackward;
    BrakeAxis.UseLeftTrigger = true;
    BrakeAxis.MinValue = 0.0f;
    BrakeAxis.MaxValue = 1.0f;
    VehicleCtx.Axes["brake"] = BrakeAxis;

    platform::InputAxisBinding SteerAxis{};
    SteerAxis.PositiveButton = platform::InputButton::MoveRight;
    SteerAxis.NegativeButton = platform::InputButton::MoveLeft;
    SteerAxis.UseMoveAxisX = true;
    SteerAxis.UseLeftStickX = true;
    SteerAxis.UseSignedAxisCurve = true;
    SteerAxis.MinValue = -1.0f;
    SteerAxis.MaxValue = 1.0f;
    VehicleCtx.Axes["steer"] = SteerAxis;

    InputActions.RegisterContext("Vehicle", std::move(VehicleCtx));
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

    if (Context.InputActions != nullptr) {
        RegisterVehicleInputContext(*Context.InputActions);
    }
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
        [&](world::EntityId Ent, const physics::CharacterControllerComponent& Char) {
            if (Char.Enabled && WorldRef.TryGet<VehicleOccupantComponent>(Ent) == nullptr) {
                CharsNeedingOccupant.push_back(Ent);
            }
        }
    );
    for (const world::EntityId Ent : CharsNeedingOccupant) {
        WorldRef.AddOrReplace<VehicleOccupantComponent>(Ent, VehicleOccupantComponent{});
    }

    // Ensure every VehicleComponent entity has a VehicleGameplayComponent for occupancy & assists.
    std::vector<std::pair<world::EntityId, std::string>> VehsNeedingGameplay;
    WorldRef.EachDeterministic<physics::VehicleComponent>([&](world::EntityId Ent,
                                                              const physics::VehicleComponent& Veh) {
        if (Veh.Enabled && WorldRef.TryGet<VehicleGameplayComponent>(Ent) == nullptr) {
            VehsNeedingGameplay.emplace_back(Ent, Veh.TuningProfile);
        }
    });
    for (const auto& [Ent, Profile] : VehsNeedingGameplay) {
        VehicleGameplayComponent GameComp{};
        GameComp.GameplayTuningProfile = Profile;
        WorldRef.AddOrReplace<VehicleGameplayComponent>(Ent, std::move(GameComp));
    }

    // Every ragdoll character can be knocked down by high-speed hits unless the scene says otherwise.
    std::vector<world::EntityId> RagdollsNeedingImpact;
    WorldRef.EachDeterministic<physics::RagdollComponent>([&](world::EntityId Ent, const physics::RagdollComponent&) {
        if (WorldRef.TryGet<PedestrianImpactComponent>(Ent) == nullptr) {
            RagdollsNeedingImpact.push_back(Ent);
        }
    });
    for (const world::EntityId Ent : RagdollsNeedingImpact) {
        WorldRef.AddOrReplace<PedestrianImpactComponent>(Ent, PedestrianImpactComponent{});
    }

    if (Context.InputActions != nullptr) {
        RegisterVehicleInputContext(*Context.InputActions);
        SyncInputContextForPlayer(WorldRef, *Context.InputActions);
    }
}

void VehicleSandboxModule::SyncInputContextForPlayer(
    world::World& ActiveWorld,
    platform::InputActionMap& InputActions
) const {
    const std::string& CurCtx = InputActions.GetActiveContext();
    if (CurCtx == "Ui" || CurCtx == "FreeCam") {
        return;
    }
    bool HasPlayer = false;
    bool PlayerInVehicle = false;
    ActiveWorld.EachDeterministic<physics::CharacterControllerComponent, VehicleOccupantComponent>(
        [&](world::EntityId /*Ent*/,
            const physics::CharacterControllerComponent& Char,
            const VehicleOccupantComponent& Occ) {
            if (Char.Enabled && Char.PlayerControlled && Occ.Enabled && !HasPlayer) {
                HasPlayer = true;
                PlayerInVehicle = Occ.IsInVehicle();
            }
        }
    );
    if (HasPlayer) {
        InputActions.SetActiveContext(PlayerInVehicle ? "Vehicle" : "Default");
    }
}

bool VehicleSandboxModule::OnRegisterSystems(world::SystemScheduler& Systems, std::string& OutError) {
    using HandlerFn = void (VehicleSandboxModule::*)(gameplay::GameModuleContext&, const gameplay::GameStepInfo&);
    const auto Add = [&](std::string Name,
                         world::SystemStage Stage,
                         std::vector<std::string> After,
                         std::vector<std::string> Before,
                         std::vector<std::string> Reads,
                         std::vector<std::string> Writes,
                         HandlerFn Handler) {
        world::SystemDesc Desc{};
        Desc.Name = std::move(Name);
        Desc.Stage = Stage;
        Desc.After = std::move(After);
        Desc.Before = std::move(Before);
        Desc.Reads = std::move(Reads);
        Desc.Writes = std::move(Writes);
        Desc.Run = gameplay::MakeGameSystemRun(
            [this, Handler](gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step) {
                (this->*Handler)(Context, Step);
            }
        );
        return Systems.AddSystem(std::move(Desc), OutError);
    };

    // Input routing runs after the engine's player bridge; vehicle commands, then hit knockdown requests, before
    // the engine's ragdoll activation and physics sync; occupant sync before, and the seated pose / steering Hand
    // IK after, the humanoid post-physics sync, ahead of the camera rig.
    return Add("vehicle_sandbox.input",
               world::SystemStage::Input,
               {"runtime.player_character_input"},
               {},
               {"CharacterController", "Vehicle"},
               {"VehicleOccupant", "VehicleGameplay"},
               &VehicleSandboxModule::HandleInputStage) &&
        Add("vehicle_sandbox.pre_physics",
            world::SystemStage::PrePhysics,
            {"runtime.root_motion_handoff"},
            {"runtime.ragdoll_activation"},
            {"Ragdoll", "RigidBody"},
            {"Transform", "CharacterController", "Vehicle", "VehicleGameplay", "VehicleOccupant"},
            &VehicleSandboxModule::HandlePrePhysicsStage) &&
        Add("vehicle_sandbox.ragdoll_impact",
            world::SystemStage::PrePhysics,
            {"vehicle_sandbox.pre_physics"},
            {"runtime.ragdoll_activation"},
            {"Transform", "CharacterController", "Vehicle", "VehicleOccupant"},
            {"Ragdoll", "PedestrianImpact"},
            &VehicleSandboxModule::HandleRagdollImpactStage) &&
        Add("vehicle_sandbox.post_physics",
            world::SystemStage::PostPhysics,
            {},
            {"runtime.humanoid_post_physics"},
            {"Name", "RigidBody", "Vehicle", "VehicleOccupant"},
            {"Transform", "CharacterController", "ThirdPersonCamera"},
            &VehicleSandboxModule::HandlePostPhysicsStage) &&
        Add("vehicle_sandbox.pre_anim",
            world::SystemStage::PostPhysics,
            {"runtime.humanoid_post_physics"},
            {"runtime.camera_rig"},
            {"Vehicle", "VehicleOccupant"},
            {"Animator", "HumanoidIk"},
            &VehicleSandboxModule::HandlePreAnimStage);
}

void VehicleSandboxModule::HandleInputStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step) {
    if (Step.ResolvedInput == nullptr || Context.InputActions == nullptr) {
        return;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const platform::ResolvedInputActions& Resolved = *Step.ResolvedInput;

    // Ensure Vehicle context exists even if input_bindings.json was hot-reloaded without it.
    RegisterVehicleInputContext(*Context.InputActions);

    // Driving commands go straight into the occupied vehicle (interaction arrives on CharacterController).
    WorldRef.EachDeterministic<physics::CharacterControllerComponent, VehicleOccupantComponent>(
        [&](world::EntityId /*Ent*/, const physics::CharacterControllerComponent& Char, VehicleOccupantComponent& Occ) {
            if (!Char.Enabled || !Char.PlayerControlled || !Occ.Enabled || !Occ.IsInVehicle()) {
                return;
            }
            const world::EntityId VehEnt = WorldRef.Resolve(Occ.OccupiedVehicle);
            auto* Veh = VehEnt.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(VehEnt) : nullptr;
            if (Veh == nullptr) {
                return;
            }
            Veh->ThrottleInput = Resolved.GetAxis("throttle");
            Veh->BrakeInput = Resolved.GetAxis("brake");
            Veh->SteerInput = Resolved.GetAxis("steer");
            Veh->HandbrakeInput = Resolved.IsActionDown("handbrake");
            if (auto* VehGame = WorldRef.TryGet<VehicleGameplayComponent>(VehEnt)) {
                VehGame->HornActive = Resolved.IsActionDown("horn");
            }
        }
    );
}

void VehicleSandboxModule::HandlePrePhysicsStage(
    gameplay::GameModuleContext& Context,
    const gameplay::GameStepInfo& Step
) {
    world::World& WorldRef = *Context.ActiveWorld;
    physics::PhysicsWorld& PhysWorld = *Context.Physics;
    const auto Dt = static_cast<f32>(Step.EffectiveSimDeltaSeconds);
    if (Dt <= 0.0f) {
        return;
    }

    // 1. Clean up stale vehicle occupancy if driver died or entered Ragdoll.
    WorldRef.EachDeterministic<physics::VehicleComponent, VehicleGameplayComponent>(
        [&](world::EntityId VehEnt, physics::VehicleComponent& Veh, VehicleGameplayComponent& VehGame) {
            if (!VehGame.Driver.IsSet()) {
                return;
            }
            const world::EntityId DriverEnt = WorldRef.Resolve(VehGame.Driver);
            const auto* Occ = DriverEnt.IsValid() ? WorldRef.TryGet<VehicleOccupantComponent>(DriverEnt) : nullptr;
            const auto* DriverChar =
                DriverEnt.IsValid() ? WorldRef.TryGet<physics::CharacterControllerComponent>(DriverEnt) : nullptr;
            const bool DriverRagdolled =
                (DriverChar != nullptr && DriverChar->State == physics::CharacterMovementState::Ragdoll);
            if (Occ == nullptr || !Occ->Enabled || !Occ->IsInVehicle() ||
                WorldRef.Resolve(Occ->OccupiedVehicle) != VehEnt || DriverRagdolled) {
                VehGame.Driver.Reset();
                VehGame.HornActive = false;
                Veh.ThrottleInput = 0.0f;
                Veh.BrakeInput = 0.0f;
                Veh.SteerInput = 0.0f;
                Veh.HandbrakeInput = false;
                Veh.ParkingBrakeEngaged = true;
            }
        }
    );

    // 2. Step vehicle enter / drive / exit state machine for all VehicleOccupant entities.
    WorldRef
        .EachDeterministic<world::TransformComponent, physics::CharacterControllerComponent, VehicleOccupantComponent>(
            [&](world::EntityId Ent,
                world::TransformComponent& Trans,
                physics::CharacterControllerComponent& Char,
                VehicleOccupantComponent& Occ) {
                if (!Char.Enabled || !Occ.Enabled) {
                    return;
                }

                // Eject occupant cleanly if Ragdoll is active.
                const auto* Rag = WorldRef.TryGet<physics::RagdollComponent>(Ent);
                if (Char.State == physics::CharacterMovementState::Ragdoll ||
                    (Rag != nullptr && Rag->IsPhysicsActive())) {
                    if (const world::EntityId LeftVeh = WorldRef.Resolve(Occ.OccupiedVehicle); LeftVeh.IsValid()) {
                        if (auto* Veh = WorldRef.TryGet<physics::VehicleComponent>(LeftVeh)) {
                            Veh->ThrottleInput = 0.0f;
                            Veh->BrakeInput = 0.0f;
                            Veh->SteerInput = 0.0f;
                            Veh->HandbrakeInput = true;
                            Veh->ParkingBrakeEngaged = true;
                        }
                        if (auto* VehGame = WorldRef.TryGet<VehicleGameplayComponent>(LeftVeh)) {
                            if (WorldRef.Resolve(VehGame->Driver) == Ent) {
                                VehGame->Driver.Reset();
                                VehGame->HornActive = false;
                            }
                        }
                    }
                    Occ.OccupiedVehicle.Reset();
                    Occ.State = VehicleOccupantState::OnFoot;
                    Occ.StateTimerSec = 0.0f;
                    Char.InteractRequested = false;
                    Char.ExternalControlActive = false;
                    return;
                }

                const physics::CharacterTuningParams& CharTuning =
                    PhysWorld.GetCharacterTuning().GetProfile(Char.TuningProfile);

                // 2a. Entering / Driving active vehicle occupancy.
                if (Occ.IsInVehicle()) {
                    const world::EntityId VehEnt = WorldRef.Resolve(Occ.OccupiedVehicle);
                    auto* Veh = VehEnt.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(VehEnt) : nullptr;
                    const auto* VehTrans =
                        VehEnt.IsValid() ? WorldRef.TryGet<world::TransformComponent>(VehEnt) : nullptr;
                    if (Veh == nullptr || !Veh->Enabled || VehTrans == nullptr) {
                        const core::Vec3 PrevFwd = SafeNormalizeQuat(Trans.Rotation) * core::Vec3{0.0f, 0.0f, 1.0f};
                        const f32 UprightYaw = (PrevFwd.x * PrevFwd.x + PrevFwd.z * PrevFwd.z > 1e-6f)
                            ? std::atan2(PrevFwd.x, PrevFwd.z)
                            : 0.0f;
                        const core::Quat UprightRot = glm::angleAxis(UprightYaw, core::Vec3{0.0f, 1.0f, 0.0f});
                        Trans.Rotation = UprightRot;
                        Occ.OccupiedVehicle.Reset();
                        Occ.State = VehicleOccupantState::OnFoot;
                        Occ.StateTimerSec = 0.0f;
                        Char.InteractRequested = false;
                        Char.ExternalControlActive = false;
                        Char.Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                        Char.HorizontalSpeedMps = 0.0f;
                        Char.State = physics::CharacterMovementState::Falling;
                        PhysWorld.TeleportCharacter(Ent, Trans.Position, UprightRot, true);
                        return;
                    }

                    const VehicleGameplayTuningParams& VehGameTuning =
                        GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehEnt, *Veh));
                    const core::WorldPos64 SeatWorldPos =
                        VehTrans->Position.Translated(VehTrans->Rotation * VehGameTuning.DriverSeatLocalOffset);
                    const core::Quat SeatWorldRot = SafeNormalizeQuat(VehTrans->Rotation);

                    if (auto* VehGame = WorldRef.TryGet<VehicleGameplayComponent>(VehEnt)) {
                        VehGame->Driver = WorldRef.MakeRef(Ent);
                    }
                    Veh->ParkingBrakeEngaged = false;
                    PhysWorld.ActivateBody(VehEnt);

                    Char.ExternalControlActive = true;
                    Char.State = physics::CharacterMovementState::ExternalControl;
                    Char.IsGrounded = false;
                    Char.HorizontalSpeedMps = 0.0f;

                    if (Occ.State == VehicleOccupantState::Entering) {
                        Char.InteractRequested = false;
                        Occ.StateTimerSec += Dt;
                        const f32 Duration = std::max(0.01f, VehGameTuning.EnterTransitionDurationSec);
                        const f32 Alpha = std::clamp(Occ.StateTimerSec / Duration, 0.0f, 1.0f);
                        const core::DVec3 Offset =
                            SeatWorldPos.OffsetFrom(Occ.TransitionStartPos) * static_cast<f64>(Alpha);
                        Trans.Position = Occ.TransitionStartPos.Translated(Offset);
                        Trans.Rotation = ShortestArcSlerp(Occ.TransitionStartRot, SeatWorldRot, Alpha);
                        if (Alpha >= 1.0f) {
                            Occ.State = VehicleOccupantState::Driving;
                            Occ.StateTimerSec = 0.0f;
                        }
                    } else {
                        Trans.Position = SeatWorldPos;
                        Trans.Rotation = SeatWorldRot;

                        if (Char.InteractRequested && Veh->SpeedKmh <= VehGameTuning.MaxSafeExitVehicleSpeedKmh) {
                            Char.InteractRequested = false;
                            const core::WorldPos64 SafeExitPos = FindSafeVehicleExitPosition(
                                PhysWorld,
                                Ent,
                                VehEnt,
                                VehTrans->Position,
                                VehTrans->Rotation,
                                VehGameTuning,
                                CharTuning
                            );
                            const core::Vec3 VehFwd = VehTrans->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                            const f32 ExitYaw = std::atan2(VehFwd.x, VehFwd.z);
                            const core::Quat UprightRot = glm::angleAxis(ExitYaw, core::Vec3{0.0f, 1.0f, 0.0f});

                            if (auto* VehGame = WorldRef.TryGet<VehicleGameplayComponent>(VehEnt)) {
                                VehGame->Driver.Reset();
                                VehGame->HornActive = false;
                            }
                            Veh->ThrottleInput = 0.0f;
                            Veh->BrakeInput = 0.0f;
                            Veh->SteerInput = 0.0f;
                            Veh->HandbrakeInput = true;
                            Veh->ParkingBrakeEngaged = true;

                            Trans.Position = SafeExitPos;
                            Trans.Rotation = UprightRot;
                            PhysWorld.TeleportCharacter(Ent, SafeExitPos, UprightRot, true);

                            // OccupiedVehicle stays set while Exiting: the exit timing comes from its profile.
                            Occ.State = VehicleOccupantState::Exiting;
                            Occ.StateTimerSec = 0.0f;
                            Char.ExternalControlActive = false;
                            Char.State = physics::CharacterMovementState::Grounded;
                            Char.Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                            Char.HorizontalSpeedMps = 0.0f;
                            return;
                        }
                        Char.InteractRequested = false;
                    }
                    if (const auto* VehRb = WorldRef.TryGet<physics::RigidBodyComponent>(VehEnt)) {
                        Char.Velocity = VehRb->LinearVelocity;
                    }
                    return;
                }

                // 2b. Complete Exiting transition timer.
                if (Occ.State == VehicleOccupantState::Exiting) {
                    Char.InteractRequested = false;
                    Occ.StateTimerSec += Dt;
                    const world::EntityId LeftVeh = WorldRef.Resolve(Occ.OccupiedVehicle);
                    const auto* LeftVehComp =
                        LeftVeh.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(LeftVeh) : nullptr;
                    const VehicleGameplayTuningParams& ExitTuning = (LeftVehComp != nullptr)
                        ? GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, LeftVeh, *LeftVehComp))
                        : GameplayTuning.GetProfile(GameplayTuning.GetDefaultProfileName());
                    const f32 Duration = std::max(0.01f, ExitTuning.ExitTransitionDurationSec);
                    if (Occ.StateTimerSec >= Duration) {
                        Occ.State = VehicleOccupantState::OnFoot;
                        Occ.StateTimerSec = 0.0f;
                        Occ.OccupiedVehicle.Reset();
                    }
                    return;
                }

                // 2c. On-Foot InteractRequested -> Enter closest unoccupied vehicle within radius.
                if (Char.InteractRequested) {
                    Char.InteractRequested = false;

                    // Each vehicle's own gameplay profile sets how close the character must be to enter it.
                    f64 BestDistSq = std::numeric_limits<f64>::max();
                    world::EntityId BestVeh{};

                    WorldRef.EachDeterministic<world::TransformComponent, physics::VehicleComponent>(
                        [&](world::EntityId VehEnt,
                            const world::TransformComponent& VehTrans,
                            const physics::VehicleComponent& CandidateVeh) {
                            if (!CandidateVeh.Enabled) {
                                return;
                            }
                            if (const auto* VehGame = WorldRef.TryGet<VehicleGameplayComponent>(VehEnt)) {
                                if (const world::EntityId DriverEnt = WorldRef.Resolve(VehGame->Driver);
                                    DriverEnt.IsValid()) {
                                    if (const auto* ExistingOcc = WorldRef.TryGet<VehicleOccupantComponent>(DriverEnt);
                                        ExistingOcc != nullptr && ExistingOcc->Enabled && ExistingOcc->IsInVehicle() &&
                                        WorldRef.Resolve(ExistingOcc->OccupiedVehicle) == VehEnt) {
                                        return;
                                    }
                                }
                            }
                            const f64 EnterRadius = static_cast<f64>(
                                GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehEnt, CandidateVeh))
                                    .EnterVehicleMaxRadiusM
                            );
                            const f64 DistSq = VehTrans.Position.DistanceSquaredTo(Trans.Position);
                            if (DistSq <= EnterRadius * EnterRadius && DistSq <= BestDistSq) {
                                BestDistSq = DistSq;
                                BestVeh = VehEnt;
                            }
                        }
                    );

                    if (BestVeh.IsValid()) {
                        if (auto* ClaimedVeh = WorldRef.TryGet<physics::VehicleComponent>(BestVeh)) {
                            ClaimedVeh->ParkingBrakeEngaged = false;
                            ClaimedVeh->HandbrakeInput = false;
                        }
                        if (auto* ClaimedGame = WorldRef.TryGet<VehicleGameplayComponent>(BestVeh)) {
                            ClaimedGame->Driver = WorldRef.MakeRef(Ent);
                        }
                        Occ.OccupiedVehicle = WorldRef.MakeRef(BestVeh);
                        Occ.TransitionStartPos = Trans.Position;
                        Occ.TransitionStartRot = SafeNormalizeQuat(Trans.Rotation);
                        Occ.State = VehicleOccupantState::Entering;
                        Occ.StateTimerSec = 0.0f;
                        Char.ExternalControlActive = true;
                        Char.State = physics::CharacterMovementState::ExternalControl;
                        Char.Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                        Char.HorizontalSpeedMps = 0.0f;
                    }
                }
            }
        );

    // 3. Apply content-layer GTA-style arcade responsiveness, speed ceiling & yaw stability assists.
    WorldRef.EachDeterministic<world::TransformComponent, physics::VehicleComponent>(
        [&](world::EntityId VehEnt, const world::TransformComponent& VehTrans, physics::VehicleComponent& Veh) {
            if (!Veh.Enabled) {
                return;
            }
            const auto* VehGame = WorldRef.TryGet<VehicleGameplayComponent>(VehEnt);
            if (VehGame != nullptr && (!VehGame->Enabled || !VehGame->EnableArcadeAssist)) {
                return;
            }
            const VehicleGameplayTuningParams& Assist =
                GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehEnt, Veh));
            const physics::VehicleTuningParams& PhysTuning = PhysWorld.GetVehicleTuning().GetProfile(Veh.TuningProfile);

            const f32 RawThrottle = std::clamp(Veh.ThrottleInput, 0.0f, 1.0f);
            const f32 RawBrake = std::clamp(Veh.BrakeInput, 0.0f, 1.0f);
            const f32 RevThresholdMps = std::max(0.2f, PhysTuning.ReverseTransitionSpeedMps);

            // Smooth top-speed drivetrain ceiling.
            if (RawThrottle > 0.01f && Veh.ForwardSpeedMps * 3.6f >= Assist.TopSpeedKmh) {
                Veh.ThrottleInput = 0.0f;
            } else if (
                RawBrake > 0.01f && RawThrottle <= 0.01f && Veh.ForwardSpeedMps <= RevThresholdMps &&
                -Veh.ForwardSpeedMps * 3.6f >= Assist.ReverseTopSpeedKmh
            ) {
                Veh.BrakeInput = 0.0f;
            }

            if (Veh.GroundedWheelCount == 0u || !PhysWorld.IsBodyActive(VehEnt)) {
                return;
            }

            f32 AvgSurfaceGrip = 0.0f;
            u32 GroundedWheels = 0u;
            for (u32 WheelIdx = 0u; WheelIdx < 4u; ++WheelIdx) {
                if (Veh.Wheels[WheelIdx].Grounded) {
                    ++GroundedWheels;
                    AvgSurfaceGrip +=
                        PhysWorld.GetSurfaces().Get(Veh.Wheels[WheelIdx].ContactSurface).TireGripMultiplier;
                }
            }
            if (GroundedWheels == 0u) {
                return;
            }
            AvgSurfaceGrip /= static_cast<f32>(GroundedWheels);
            const f32 GroundedRatio = static_cast<f32>(GroundedWheels) * 0.25f;
            const f32 TractionScale = GroundedRatio * std::clamp(AvgSurfaceGrip, 0.10f, 2.0f);
            const f32 ChassisMass = std::max(50.0f, PhysTuning.ChassisMassKg);

            const core::Quat Rot = SafeNormalizeQuat(VehTrans.Rotation);
            const core::Vec3 WorldForward = Rot * core::Vec3{0.0f, 0.0f, 1.0f};
            const core::Vec3 WorldUp = Rot * core::Vec3{0.0f, 1.0f, 0.0f};
            const core::Vec3 WorldRight = glm::cross(WorldForward, WorldUp);
            const core::Vec3 LinVel = PhysWorld.GetLinearVelocity(VehEnt);
            const f32 ForwardMps = glm::dot(LinVel, WorldForward);
            const core::Vec3 PlanarVel = LinVel - WorldUp * glm::dot(LinVel, WorldUp);
            const f32 PlanarSpeed = glm::length(PlanarVel);

            f32 ForwardCmd = 0.0f;
            f32 BrakeCmd = 0.0f;
            if (RawThrottle > 0.01f && RawBrake <= 0.01f) {
                if (ForwardMps < -RevThresholdMps) {
                    BrakeCmd = RawThrottle;
                } else {
                    ForwardCmd = RawThrottle;
                }
            } else if (RawBrake > 0.01f && RawThrottle <= 0.01f) {
                if (ForwardMps > RevThresholdMps || Veh.HandbrakeInput) {
                    BrakeCmd = RawBrake;
                } else {
                    ForwardCmd = -RawBrake;
                }
            }

            // 3a. Low/mid-speed launch & reverse assist tapering smoothly to 0 at TopSpeedKmh.
            if (ForwardCmd > 0.01f && Assist.ArcadeDriveAccelMps2 > 0.0f) {
                const f32 TopMps = std::max(2.0f, Assist.TopSpeedKmh / 3.6f);
                const f32 Envelope = std::clamp(1.0f - std::max(0.0f, ForwardMps) / TopMps, 0.0f, 1.0f);
                PhysWorld.AddForce(
                    VehEnt,
                    WorldForward * (ChassisMass * Assist.ArcadeDriveAccelMps2 * ForwardCmd * Envelope * TractionScale),
                    false
                );
            } else if (ForwardCmd < -0.01f && Assist.ArcadeDriveAccelMps2 > 0.0f) {
                const f32 RevTopMps = std::max(2.0f, Assist.ReverseTopSpeedKmh / 3.6f);
                const f32 Envelope = std::clamp(1.0f - std::max(0.0f, -ForwardMps) / RevTopMps, 0.0f, 1.0f);
                PhysWorld.AddForce(
                    VehEnt,
                    WorldForward *
                        (ChassisMass * Assist.ArcadeDriveAccelMps2 * 0.85f * ForwardCmd * Envelope * TractionScale),
                    false
                );
            }

            // 3b. Service braking & natural coasting deceleration.
            if (BrakeCmd > 0.01f && RawThrottle <= 0.01f && !Veh.ParkingBrakeEngaged && PlanarSpeed > 0.05f &&
                Assist.ArcadeBrakeDecelMps2 > 0.0f) {
                const core::Vec3 PlanarDir = PlanarVel / PlanarSpeed;
                const f32 DecelAccel =
                    std::min(PlanarSpeed / Dt, Assist.ArcadeBrakeDecelMps2 * BrakeCmd * TractionScale);
                PhysWorld.AddForce(VehEnt, -PlanarDir * (ChassisMass * DecelAccel * 0.55f), false);
            } else if (
                RawThrottle <= 0.01f && RawBrake <= 0.01f && !Veh.HandbrakeInput && PlanarSpeed > 0.08f &&
                Assist.CoastDecelMps2 > 0.0f
            ) {
                const core::Vec3 PlanarDir = PlanarVel / PlanarSpeed;
                const f32 CoastAccel = std::min(PlanarSpeed / Dt, Assist.CoastDecelMps2 * TractionScale);
                PhysWorld.AddForce(VehEnt, -PlanarDir * (ChassisMass * CoastAccel), false);
            }

            // 3c. Lateral grip damping & cornering/straightening yaw assist (suspended during handbrake drift).
            if (GroundedWheels >= 2u && !Veh.HandbrakeInput) {
                if (Assist.ArcadeLateralGripDamping > 0.0f) {
                    const f32 LatMps = glm::dot(LinVel, WorldRight);
                    if (std::abs(LatMps) > 0.05f) {
                        const f32 MaxLatAccel = std::abs(LatMps) / Dt;
                        const f32 LatDampAccel = std::clamp(
                            LatMps * Assist.ArcadeLateralGripDamping * TractionScale,
                            -MaxLatAccel,
                            MaxLatAccel
                        );
                        PhysWorld.AddForce(VehEnt, -WorldRight * (ChassisMass * LatDampAccel), false);
                    }
                }

                const core::Vec3 AngVel = PhysWorld.GetAngularVelocity(VehEnt);
                const f32 CurrentYawRad = glm::dot(AngVel, WorldUp);
                const f32 DesiredSteer = std::clamp(Veh.SteerInput, -1.0f, 1.0f) * Veh.EffectiveSteerScale;
                if (std::abs(Veh.CurrentSteerInput) > 0.02f && std::abs(ForwardMps) > 0.5f &&
                    Assist.ArcadeTurnAssist > 0.0f) {
                    const f32 SignedSpeedScale = std::clamp(ForwardMps / 8.0f, -1.0f, 1.0f);
                    const f32 DesiredYawRad = -Veh.CurrentSteerInput * SignedSpeedScale *
                        glm::radians(PhysTuning.MaxSteerAngleDeg) * 1.25f * Veh.EffectiveSteerScale;
                    const f32 YawError = DesiredYawRad - CurrentYawRad;
                    if (YawError * DesiredYawRad > 0.0f) {
                        const f32 TurnAlpha = std::clamp(Assist.ArcadeTurnAssist * TractionScale * Dt, 0.0f, 0.35f);
                        PhysWorld.SetAngularVelocity(VehEnt, AngVel + WorldUp * (YawError * TurnAlpha));
                    }
                } else if (
                    std::abs(DesiredSteer) <= 0.02f && Assist.YawStabilityDamping > 0.0f &&
                    std::abs(CurrentYawRad) > 1e-4f
                ) {
                    const f32 NewYawRad = CurrentYawRad * std::exp(-Assist.YawStabilityDamping * TractionScale * Dt);
                    PhysWorld.SetAngularVelocity(VehEnt, AngVel + WorldUp * (NewYawRad - CurrentYawRad));
                }
            }
        }
    );
}

void VehicleSandboxModule::HandleRagdollImpactStage(
    gameplay::GameModuleContext& Context,
    const gameplay::GameStepInfo& Step
) {
    world::World& WorldRef = *Context.ActiveWorld;
    physics::PhysicsWorld& PhysWorld = *Context.Physics;

    // Knockdown rules for one pedestrian, or nullptr when it cannot be knocked down right now.
    const auto FindImpactRules = [&](world::EntityId Ent,
                                     const physics::RagdollComponent& Rag) -> const PedestrianImpactTuningParams* {
        const auto* Impact = WorldRef.TryGet<PedestrianImpactComponent>(Ent);
        if (Impact == nullptr || !Impact->Enabled || !Rag.Enabled || Rag.IsPhysicsActive() || Rag.TriggerRequested) {
            return nullptr;
        }
        return &ImpactTuning.GetProfile(
            Impact->ImpactTuningProfile.empty() ? std::string_view{Rag.TuningProfile}
                                                : std::string_view{Impact->ImpactTuningProfile}
        );
    };

    // 1. High-speed vehicle chassis OBB vs standing pedestrian capsule (simulated ticks only).
    if (Step.EffectiveSimDeltaSeconds > 0.0) {
        WorldRef.EachDeterministic<world::TransformComponent, physics::RagdollComponent>(
            [&](world::EntityId Ent, const world::TransformComponent& Trans, physics::RagdollComponent& Rag) {
                const PedestrianImpactTuningParams* Rules = FindImpactRules(Ent, Rag);
                if (Rules == nullptr) {
                    return;
                }
                const auto* Occ = WorldRef.TryGet<VehicleOccupantComponent>(Ent);
                if (Occ != nullptr && Occ->IsInVehicle()) {
                    return;
                }
                const auto* SelfChar = WorldRef.TryGet<physics::CharacterControllerComponent>(Ent);
                const physics::RagdollTuningParams& RagTuning =
                    PhysWorld.GetRagdollTuning().GetProfile(Rag.TuningProfile);
                const f32 SpeedThresh = std::max(0.5f, Rules->ImpactSpeedThresholdMps);
                const f32 ImpulseThresh = std::max(10.0f, Rules->ImpactImpulseThresholdNs);
                const f32 RagMassKg = std::max(10.0f, RagTuning.TotalMassKg);

                const physics::CharacterTuningParams& CharTuning = PhysWorld.GetCharacterTuning().GetProfile(
                    (SelfChar != nullptr) ? SelfChar->TuningProfile : std::string_view{"default"}
                );
                const f32 CharRadius = std::max(0.15f, CharTuning.CapsuleRadiusM + 0.07f);
                const f32 CharHalfH =
                    std::max(0.40f, CharTuning.StandingCapsuleHalfHeightM + CharTuning.CapsuleRadiusM);
                const core::WorldPos64 CharCenter = Trans.Position.Translated(core::Vec3{0.0f, CharHalfH, 0.0f});

                WorldRef.EachDeterministic<world::TransformComponent, physics::VehicleComponent>(
                    [&](world::EntityId VehEnt,
                        const world::TransformComponent& VehTrans,
                        const physics::VehicleComponent& Veh) {
                        if (Rag.TriggerRequested || !Veh.Enabled || VehEnt == Ent) {
                            return;
                        }
                        const f32 VehSpeedMps = std::abs(Veh.SpeedKmh) / 3.6f;
                        if (VehSpeedMps < SpeedThresh) {
                            return;
                        }
                        const physics::VehicleTuningParams& VehTuning =
                            PhysWorld.GetVehicleTuning().GetProfile(Veh.TuningProfile);
                        const core::WorldPos64 BoxCenter =
                            VehTrans.Position.Translated(VehTrans.Rotation * VehTuning.ChassisShapeLocalOffset);
                        const core::DVec3 RelD = CharCenter.OffsetFrom(BoxCenter);
                        const core::Vec3 RelLocal = glm::inverse(VehTrans.Rotation) *
                            core::Vec3{static_cast<f32>(RelD.x), static_cast<f32>(RelD.y), static_cast<f32>(RelD.z)};
                        const core::Vec3 Expanded =
                            VehTuning.ChassisHalfExtents + core::Vec3{CharRadius, CharHalfH, CharRadius};
                        if (std::abs(RelLocal.x) <= Expanded.x && std::abs(RelLocal.y) <= Expanded.y &&
                            std::abs(RelLocal.z) <= Expanded.z) {
                            core::Vec3 LaunchDir = VehTrans.Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                            if (Veh.ForwardSpeedMps < 0.0f) {
                                LaunchDir = -LaunchDir;
                            }
                            const f32 EstImp = RagMassKg * VehSpeedMps;
                            if (EstImp >= ImpulseThresh || VehSpeedMps >= SpeedThresh) {
                                Rag.PendingImpulseNs = LaunchDir * (EstImp * Rules->VehicleHitLaunchScale) +
                                    core::Vec3{0.0f, EstImp * Rules->VehicleHitUpwardScale, 0.0f};
                                Rag.TriggerRequested = true;
                            }
                        }
                    }
                );
            }
        );
    }

    // 2. Any hard solver contact from the last physics step (other pedestrians, props, walls).
    const auto LastContacts = PhysWorld.GetLastStepContacts();
    WorldRef.EachDeterministic<world::TransformComponent, physics::RagdollComponent>(
        [&](world::EntityId Ent, const world::TransformComponent& /*Trans*/, physics::RagdollComponent& Rag) {
            const PedestrianImpactTuningParams* Rules = FindImpactRules(Ent, Rag);
            if (Rules == nullptr) {
                return;
            }
            const physics::RagdollTuningParams& RagTuning = PhysWorld.GetRagdollTuning().GetProfile(Rag.TuningProfile);
            const f32 SpeedThresh = std::max(0.5f, Rules->ImpactSpeedThresholdMps);
            const f32 ImpulseThresh = std::max(10.0f, Rules->ImpactImpulseThresholdNs);
            const f32 RagMassKg = std::max(10.0f, RagTuning.TotalMassKg);
            for (const physics::CollisionContactEvent& Ev : LastContacts) {
                if (Ev.IsTriggerOverlap || (Ev.EntityA != Ent && Ev.EntityB != Ent)) {
                    continue;
                }
                if (Ev.RelativeSpeed >= SpeedThresh || Ev.NormalImpulse >= ImpulseThresh) {
                    const core::Vec3 PushDir = (Ev.EntityA == Ent) ? -Ev.WorldNormal : Ev.WorldNormal;
                    Rag.PendingImpulseNs = PushDir * std::max(Ev.NormalImpulse, RagMassKg * Ev.RelativeSpeed) +
                        core::Vec3{0.0f, Rules->ContactUpwardPopImpulseNs, 0.0f};
                    Rag.TriggerRequested = true;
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
            [&](world::EntityId /*Ent*/,
                world::TransformComponent& Trans,
                physics::CharacterControllerComponent& Char,
                const VehicleOccupantComponent& Occ) {
                if (!Char.Enabled || !Occ.Enabled || Occ.State != VehicleOccupantState::Driving) {
                    return;
                }
                const world::EntityId VehEnt = WorldRef.Resolve(Occ.OccupiedVehicle);
                if (!VehEnt.IsValid()) {
                    return;
                }
                const auto* VehTrans = WorldRef.TryGet<world::TransformComponent>(VehEnt);
                const auto* Veh = WorldRef.TryGet<physics::VehicleComponent>(VehEnt);
                if (VehTrans == nullptr || Veh == nullptr) {
                    return;
                }
                const VehicleGameplayTuningParams& VehGameTuning =
                    GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehEnt, *Veh));
                Trans.Position =
                    VehTrans->Position.Translated(VehTrans->Rotation * VehGameTuning.DriverSeatLocalOffset);
                Trans.Rotation = SafeNormalizeQuat(VehTrans->Rotation);
                if (const auto* VehRb = WorldRef.TryGet<physics::RigidBodyComponent>(VehEnt)) {
                    Char.Velocity = VehRb->LinearVelocity;
                }
            }
        );

    // 2. Switch ThirdPersonCamera FocusEntity & TuningProfile ("default" <-> "vehicle") cleanly.
    WorldRef.EachDeterministic<runtime::ThirdPersonCameraComponent>([&](world::EntityId /*CamEnt*/,
                                                                        runtime::ThirdPersonCameraComponent& Rig) {
        if (!Rig.Enabled) {
            return;
        }
        world::EntityId Target = Rig.TargetEntity;
        if (!Target.IsValid() || !WorldRef.IsAlive(Target)) {
            if (Rig.TargetEntityUuid.IsValid()) {
                Target = WorldRef.FindEntityByUuid(Rig.TargetEntityUuid);
            }
            if (!Target.IsValid() && !Rig.TargetEntityName.empty()) {
                Target = WorldRef.FindEntityByName(Rig.TargetEntityName);
            }
        }
        if (!Target.IsValid()) {
            return;
        }
        const auto* Occ = WorldRef.TryGet<VehicleOccupantComponent>(Target);
        const world::EntityId OccupiedVeh = (Occ != nullptr && Occ->Enabled && Occ->IsInVehicle())
            ? WorldRef.Resolve(Occ->OccupiedVehicle)
            : world::EntityId{};
        if (OccupiedVeh.IsValid()) {
            Rig.FocusEntity = OccupiedVeh;
            Rig.TuningProfile = "vehicle";
        } else if (WorldRef.TryGet<physics::VehicleComponent>(Target) != nullptr) {
            Rig.FocusEntity = Target;
            Rig.TuningProfile = "vehicle";
        } else {
            Rig.FocusEntity = world::EntityId{};
            if (Rig.TuningProfile == "vehicle") {
                Rig.TuningProfile = "default";
            }
        }
    });

    // 3. Synchronize InputActionMap active context for next tick's evaluation.
    if (Context.InputActions != nullptr) {
        SyncInputContextForPlayer(WorldRef, *Context.InputActions);
    }
}

void VehicleSandboxModule::HandlePreAnimStage(
    gameplay::GameModuleContext& Context,
    const gameplay::GameStepInfo& /*Step*/
) {
    world::World& WorldRef = *Context.ActiveWorld;

    // Drive seated custom animation state ("SitDriving") and steering-wheel Hand IK targets.
    WorldRef.EachDeterministic<VehicleOccupantComponent>([&](world::EntityId Ent, const VehicleOccupantComponent& Occ) {
        if (!Occ.Enabled) {
            return;
        }
        auto* Animator = WorldRef.TryGet<anim::AnimatorComponent>(Ent);
        auto* Ik = WorldRef.TryGet<anim::HumanoidIkComponent>(Ent);

        if (Occ.IsInVehicle()) {
            if (Animator != nullptr) {
                Animator->LocomotionState = anim::LocomotionAnimState::CustomState;
                Animator->CustomStateName = "SitDriving";
            }
            if (Ik != nullptr && Ik->EnableHandIk) {
                const world::EntityId VehEnt = (Occ.State == VehicleOccupantState::Driving)
                    ? WorldRef.Resolve(Occ.OccupiedVehicle)
                    : world::EntityId{};
                const auto* Veh = VehEnt.IsValid() ? WorldRef.TryGet<physics::VehicleComponent>(VehEnt) : nullptr;
                if (Veh != nullptr) {
                    const f32 SteerInput = Veh->CurrentSteerInput;
                    const VehicleGameplayTuningParams& VehGameTuning =
                        GameplayTuning.GetProfile(ResolveVehicleGameplayProfile(WorldRef, VehEnt, *Veh));
                    const core::Vec3 WheelCenterModel = VehGameTuning.SteeringWheelLocalCenter;
                    const f32 WheelRadius = VehGameTuning.SteeringWheelRadiusM;
                    const f32 WheelAngle = -SteerInput * glm::radians(VehGameTuning.SteeringWheelMaxSpinDeg);
                    const core::Quat WheelTilt =
                        glm::angleAxis(glm::radians(VehGameTuning.SteeringWheelTiltDeg), core::Vec3{1.0f, 0.0f, 0.0f});
                    const core::Quat WheelSpin = glm::angleAxis(WheelAngle, core::Vec3{0.0f, 0.0f, 1.0f});
                    const core::Quat WheelFrame = WheelTilt * WheelSpin;
                    Ik->LeftHandTargetModel = WheelCenterModel + (WheelFrame * core::Vec3{WheelRadius, 0.03f, 0.0f});
                    Ik->RightHandTargetModel = WheelCenterModel + (WheelFrame * core::Vec3{-WheelRadius, 0.03f, 0.0f});
                    Ik->HandIkWeight = 1.0f;
                } else {
                    Ik->HandIkWeight = 0.0f;
                }
            }
        } else if (Ik != nullptr && Ik->EnableHandIk && Ik->HandIkWeight > 0.0f) {
            Ik->HandIkWeight = 0.0f;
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
    const auto NameOf = [&WorldRef](world::EntityId Ent) {
        const auto* NameComp =
            Ent.IsValid() && WorldRef.IsAlive(Ent) ? WorldRef.TryGet<world::NameComponent>(Ent) : nullptr;
        return NameComp != nullptr ? NameComp->Name : std::string{};
    };

    nlohmann::json Player = nullptr;
    WorldRef.EachDeterministic<physics::CharacterControllerComponent, VehicleOccupantComponent>(
        [&](world::EntityId Ent,
            const physics::CharacterControllerComponent& Char,
            const VehicleOccupantComponent& Occ) {
            if (!Player.is_null() || !Char.Enabled || !Char.PlayerControlled || !Occ.Enabled) {
                return;
            }
            Player = nlohmann::json{
                {"name", NameOf(Ent)},
                {"state", VehicleOccupantStateToString(Occ.State)},
                {"in_vehicle", Occ.IsInVehicle()},
                {"vehicle", NameOf(WorldRef.Resolve(Occ.OccupiedVehicle))},
                {"state_timer_sec", Occ.StateTimerSec},
            };
        }
    );

    nlohmann::json Vehicles = nlohmann::json::array();
    WorldRef.EachDeterministic<physics::VehicleComponent, VehicleGameplayComponent>(
        [&](world::EntityId Ent, const physics::VehicleComponent& Veh, const VehicleGameplayComponent& Gameplay) {
            Vehicles.push_back({
                {"name", NameOf(Ent)},
                {"speed_kmh", Veh.SpeedKmh},
                {"driver", NameOf(WorldRef.Resolve(Gameplay.Driver))},
                {"horn_active", Gameplay.HornActive},
            });
        }
    );

    u32 Pedestrians = 0;
    u32 KnockedDown = 0;
    WorldRef.EachDeterministic<physics::RagdollComponent, PedestrianImpactComponent>(
        [&](world::EntityId /*Ent*/,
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
    if (Context.InputActions != nullptr) {
        Json["input_context"] = Context.InputActions->GetActiveContext();
    }
    return Json;
}

}  // namespace plana::games::vehicle_sandbox
