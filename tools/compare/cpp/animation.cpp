// Characters that move at random with the C++ engine: what each of them shows after every tick. examples/animation.rs
// moves the same characters in the same way and reads what this program writes.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include "plana/anim/SpringBoneRuntimeComponent.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/anim/FootPlacement.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobPool.h"
#include "plana/core/PathText.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"
#include "plana/world/WorldSystems.h"
#include "support.h"

namespace plana::gameplay {
struct GameplayWriteKey {};
}  // namespace plana::gameplay

using namespace plana;
using compare::Random;
using compare::WriteMatrices;
using compare::WriteNumbers;
using core::Vec2;
using core::Vec3;

namespace {

constexpr f32 TickSec = 1.0f / 60.0f;
constexpr std::array<const char*, 5> Players{"blend_space", "hybrid", "motion_matching_basic", "motion_matching", "clip"};
const std::string Mpfb = "engine://models/mpfb2_human/mpfb2_human.glb";
const std::string Vroid = "engine://models/vroid_sample_a/vroid_sample_a.vrm";

f64 SlopeM(f64 X, f64 Z) {
    return 0.08 * std::sin(0.9 * X) + 0.05 * std::cos(1.3 * Z);
}

Vec2 InLocal(const Vec2& World, f32 YawRad) {
    const f32 Cos = std::cos(YawRad);
    const f32 Sin = std::sin(YawRad);
    return Vec2{Cos * World.x - Sin * World.y, Sin * World.x + Cos * World.y};
}

// Walks, runs, turns, jumps, falls and is teleported.
struct Mover {
    Random Rng;
    core::WorldPosition64 Position{};
    f64 FloorM = 0.0;
    u32 TeleportSerial = 0;
    f32 YawRad = 0.0f;
    Vec2 VelocityMps{0.0f, 0.0f};
    Vec2 Direction{0.0f, -1.0f};
    f32 AskedMps = 0.0f;
    std::optional<f32> AimYawRad;
    bool Crouches = false;
    f32 UntilChangeSec = 0.5f;
    bool InAir = false;
    f32 RiseMps = 0.0f;
    f32 GetsUpSec = 0.0f;
    bool OnBack = false;

    void ChangeMind() {
        constexpr std::array<f32, 6> SpeedsMps{0.0f, 0.9f, 1.6f, 2.7f, 4.0f, 0.0f};
        AskedMps = SpeedsMps[Rng.Next() % SpeedsMps.size()];
        const f32 AnyYawRad = Rng.In(-3.1f, 3.1f);
        const f32 TravelYawRad = Rng.OneIn(3) ? YawRad + 3.1f : AnyYawRad;
        Direction = core::YawForwardXz(TravelYawRad);
        const f32 FacingRad = Rng.In(-3.1f, 3.1f);
        AimYawRad = Rng.OneIn(3) ? std::optional{FacingRad} : std::nullopt;
        Crouches = Rng.OneIn(6);
        UntilChangeSec = Rng.In(0.3f, 2.5f);
    }

    void Step() {
        UntilChangeSec -= TickSec;
        if (UntilChangeSec <= 0.0f) {
            ChangeMind();
        }
        const Vec2 Change = Direction * AskedMps - VelocityMps;
        const f32 MaxChange = 12.0f * TickSec;
        VelocityMps += glm::length(Change) > MaxChange ? Change * (MaxChange / glm::length(Change)) : Change;
        const f32 GoalYawRad =
            AimYawRad.has_value() ? *AimYawRad : (AskedMps > 0.0f ? core::YawRadOfXz(Direction) : YawRad);
        const f32 MaxTurnRad = 7.0f * TickSec;
        YawRad = core::WrapSignedRad(
            YawRad + std::clamp(core::WrapSignedRad(GoalYawRad - YawRad), -MaxTurnRad, MaxTurnRad)
        );
        Position.X += static_cast<f64>(VelocityMps.x * TickSec);
        Position.Z += static_cast<f64>(VelocityMps.y * TickSec);
        const bool Jumps = Rng.OneIn(240);
        const bool Falls = Rng.OneIn(500);
        const bool Lies = Rng.OneIn(900);
        const bool Teleports = Rng.OneIn(700);
        if (InAir) {
            RiseMps -= 9.81f * TickSec;
            Position.Y += static_cast<f64>(RiseMps * TickSec);
        } else if (Jumps || Falls) {
            InAir = true;
            RiseMps = Jumps ? 4.5f : 0.0f;
            FloorM -= Jumps ? 0.0 : 0.4;
        }
        const f64 GroundM = FloorM + SlopeM(Position.X, Position.Z);
        if (!InAir || Position.Y <= GroundM) {
            Position.Y = GroundM;
            InAir = InAir && RiseMps > 0.0f;
        }
        GetsUpSec = std::max(0.0f, GetsUpSec - TickSec);
        if (Lies && !InAir) {
            GetsUpSec = 1.2f;
            OnBack = Rng.OneIn(2);
        }
        if (Teleports) {
            Position.X += 10.0;
            ++TeleportSerial;
        }
    }

    [[nodiscard]] anim::LocomotionInputRuntimeComponent Input(bool KnowsLimits) const {
        anim::LocomotionInputRuntimeComponent Input{};
        if (InAir) {
            Input.Posture = anim::LocomotionAnimationState::Jumping;
        } else if (GetsUpSec > 0.0f) {
            Input.Posture =
                OnBack ? anim::LocomotionAnimationState::GetUpBack : anim::LocomotionAnimationState::GetUpFront;
        }
        Input.OnGround = !InAir;
        Input.LocomotionSpeedMps = glm::length(VelocityMps);
        Input.LocalMoveVelocityXzMps = InLocal(VelocityMps, YawRad);
        Input.LocalMoveInput = AskedMps > 0.0f ? InLocal(Direction, YawRad) : Vec2{0.0f, 0.0f};
        Input.AskedSpeedMps = AskedMps;
        if (AimYawRad.has_value()) {
            Input.LocalFacingYawRad = core::Radians{core::WrapSignedRad(*AimYawRad - YawRad)};
        }
        if (KnowsLimits) {
            Input.LocalMoveLimits.AccelerationMps2 = 12.0f;
            Input.LocalMoveLimits.DecelerationMps2 = 15.0f;
            Input.LocalMoveLimits.TurnRateRadPerSec = 7.0f;
            Input.LocalMoveLimits.TurnFrictionPerSec = 8.0f;
        }
        Input.Crouching = Crouches;
        Input.Falling = InAir && RiseMps < 0.0f;
        Input.VerticalSpeedMps = InAir ? RiseMps : 0.0f;
        return Input;
    }
};

struct Character {
    std::string Name;
    world::EntityId Entity{};
    Mover Move;
    bool PlaysGraph = false;
    u32 DrivenTicks = 0;
    u32 OverrideTicks = 0;
};

struct Stage {
    core::JobPool Jobs;
    platform::VirtualFileSystem Vfs;
    asset::AssetManager Assets;
    anim::AnimationEngine Engine;
    world::World World;
    world::SystemScheduler Systems;
    std::vector<Character> Characters;

    explicit Stage(const std::string& Content) {
        Jobs.Initialize(3);
        Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = Content});
        if (!Assets.Initialize(Vfs, Jobs)) {
            std::abort();
        }
        Engine.GetAnimationGraphs().SetFileSystem(&Vfs);
        anim::AnimationEngine::RegisterComponents(World);
        World.SetService(Assets);
        World.SetService(Jobs);
        if (!world::AddWorldSystems(Systems) || !anim::AddAnimationSystems(Systems, World, Engine)) {
            std::abort();
        }
        for (u32 Copy = 0; Copy < 2; ++Copy) {
            for (const std::string& Model : {Mpfb, Vroid}) {
                for (const char* Player : Players) {
                    Spawn(Model, Player);
                }
            }
        }
    }

    void Spawn(const std::string& Model, const std::string& Player) {
        Character New;
        New.Move.Rng.State = 9000u + Characters.size();
        New.Name = Player + (Model == Mpfb ? ".mpfb" : ".vroid");
        New.PlaysGraph = Player != "clip";
        New.Entity = World.Spawn("Character" + std::to_string(Characters.size()));
        World.AddOrReplace<world::TransformComponent>(New.Entity);
        auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(New.Entity);
        Mesh.SkeletonAssetPath = core::SkeletonPath(core::PathText{Model + "/skeleton"});
        Mesh.AvatarAssetPath = core::AvatarPath(core::PathText{Model + "/avatar"});
        World.AddOrReplace<anim::AnimatorComponent>(New.Entity).PlaybackSpeedScale =
            Characters.size() % 4 == 3 ? 1.2f : 1.0f;
        if (New.PlaysGraph) {
            World.AddOrReplace<anim::AnimationGraphPlayerComponent>(New.Entity).Graph = core::AnimationGraphPath(
                core::PathText{"engine://animation_graphs/humanoid_" + Player + ".animgraph.json"}
            );
        } else {
            auto& Clip = World.AddOrReplace<anim::AnimationClipPlayerComponent>(New.Entity);
            Clip.ClipAssetPath = core::AnimationClipPath(core::PathText{Mpfb + "/anim_RollRootMotion"});
            Clip.ExtractRootMotion = true;
        }
        World.AddOrReplace<anim::LookAtIkComponent>(New.Entity);
        World.AddOrReplace<anim::HandIkComponent>(New.Entity);
        World.AddOrReplace<anim::ExpressionComponent>(New.Entity);
        World.AddOrReplace<anim::SpringBoneComponent>(New.Entity);
        Characters.push_back(std::move(New));
    }

    void Move(Character& One, usize Index) {
        Mover& Move = One.Move;
        Random& Rng = Move.Rng;
        Move.Step();
        world::TransformComponent Transform;
        Transform.Position = Move.Position;
        Transform.Rotation = glm::angleAxis(Move.YawRad, core::Axis::Up);
        Transform.TeleportSerial = Move.TeleportSerial;
        World.Set(One.Entity, Transform);
        const anim::LocomotionInputRuntimeComponent Input = Move.Input(Index % 3 != 0);
        World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWriteKey{}, One.Entity) = Input;
        if (One.PlaysGraph) {
            const anim::FootPlacementPose Pose{
                .Transform = Transform,
                .Avatar = anim::FindEntityAvatar(World, One.Entity),
                .ModelMatrices = anim::FindModelSpaceMatrices(World, One.Entity),
                .Input = &Input,
            };
            const auto Probe = [&Move](const core::WorldPosition64& Origin, f64 DistanceM) {
                const f64 GroundM = Move.FloorM + SlopeM(Origin.X, Origin.Z);
                const Vec3 Normal{
                    static_cast<f32>(-0.072 * std::cos(0.9 * Origin.X)),
                    1.0f,
                    static_cast<f32>(0.065 * std::sin(1.3 * Origin.Z)),
                };
                return anim::FootGroundHit{
                    .Hit = Origin.Y - GroundM <= DistanceM,
                    .Position = {Origin.X, GroundM, Origin.Z},
                    .Normal = glm::normalize(Normal),
                };
            };
            anim::UpdateFootPlacement(
                {},
                Pose,
                TickSec,
                Probe,
                World.GetOrAdd<anim::FootPlacementRuntimeComponent>(gameplay::GameplayWriteKey{}, One.Entity)
            );
        }
        if (Rng.OneIn(90)) {
            auto& LookAt = World.Get<anim::LookAtIkComponent>(One.Entity);
            const Vec3 Away = Rng.Vector(3.0f);
            LookAt.TargetWorldPosition = {
                Move.Position.X + static_cast<f64>(Away.x),
                Move.Position.Y + 1.5 + static_cast<f64>(Away.y),
                Move.Position.Z + static_cast<f64>(Away.z)
            };
            LookAt.Weight = Rng.OneIn(3) ? 0.0f : Rng.In(0.0f, 1.0f);
        }
        if (Rng.OneIn(120)) {
            auto& Hands = World.Get<anim::HandIkComponent>(One.Entity);
            Hands.LeftTargetModelM = Vec3{-0.18f, 1.02f, -0.42f} + Rng.Vector(0.2f);
            Hands.RightTargetModelM = Vec3{0.18f, 1.02f, -0.42f} + Rng.Vector(0.2f);
            Hands.Weight = Rng.OneIn(2) ? 0.0f : Rng.In(0.0f, 1.0f);
        }
        if (Rng.OneIn(100)) {
            auto& Expression = World.Get<anim::ExpressionComponent>(One.Entity);
            Expression.HappyWeight = Rng.In(0.0f, 1.0f);
            Expression.OhWeight = Rng.In(0.0f, 1.0f);
        }
        SendRequests(One);
    }

    void SendRequests(Character& One) {
        Random& Rng = One.Move.Rng;
        const world::EntityRef Target = World.MakeRef(One.Entity);
        if (Rng.OneIn(300)) {
            constexpr std::array<const char*, 4> States{"Rolling", "GetUpBack", "GetUpFront", ""};
            World.SendRequest(anim::AnimationActionRequest{
                .Target = Target, .StateName = core::StringId::FromText(States[Rng.Next() % States.size()])
            });
        }
        if (Rng.OneIn(200)) {
            const std::array<std::string, 4> Actions{"HitRecoil", "Wave", Mpfb + "/anim_WaveUpperBody", ""};
            const auto Action = core::StringId::FromText(Actions[Rng.Next() % Actions.size()]);
            World.SendRequest(anim::AnimationUpperBodyActionRequest{
                .Target = Target, .ActionName = Action, .Weight = Rng.In(0.3f, 1.0f)
            });
        }
        if (Rng.OneIn(250)) {
            auto& Animator = World.Get<anim::AnimatorComponent>(One.Entity);
            Animator.UpperBodyAction = core::StringId::FromText(Rng.OneIn(2) ? "Wave" : "");
            Animator.UpperBodyWeight = Rng.In(0.0f, 1.0f);
        }
        if (Rng.OneIn(800)) {
            One.DrivenTicks = 30;
        }
        if (One.DrivenTicks > 0) {
            World.SendRequest(anim::AnimationExternalDriveRequest{
                .Target = Target,
                .ClipPath = core::AnimationClipPath(core::PathText{Mpfb + "/anim_WalkFwd"}),
                .TimeSec = static_cast<f32>(One.DrivenTicks) * TickSec,
                .Cut = One.DrivenTicks == 30,
            });
            --One.DrivenTicks;
        }
        if (!One.PlaysGraph) {
            return;
        }
        if (Rng.OneIn(900)) {
            One.OverrideTicks = 40;
        }
        World.Get<anim::AnimationGraphPlayerComponent>(One.Entity).OverrideClipPath =
            One.OverrideTicks > 0 ? core::AnimationClipPath(core::PathText{Mpfb + "/anim_RunFwd"})
                                  : core::AnimationClipPath{};
        One.OverrideTicks -= One.OverrideTicks > 0 ? 1u : 0u;
    }

    void RunTick(f32 DeltaSec) {
        World.ClearMessages();
        World.SetResource(
            world::FixedTime{
                .DeltaSec = DeltaSec,
                .Deterministic = true,
                .Pause = DeltaSec > 0.0f ? world::TimePause::None : world::TimePause::ByTools,
            }
        );
        world::SystemContext Context{.TargetWorld = &World, .Stage = world::SystemStage::Animation};
        if (!Systems.RunStage(world::SystemStage::Animation, Context)) {
            std::abort();
        }
    }

    void Write(const Character& One) {
        const auto Label = [&One](const char* What) {
            return One.Name + "." + What;
        };
        const auto Flag = [](bool Value) {
            return Value ? 1.0f : 0.0f;
        };
        const auto& Run = World.Get<anim::AnimatorRuntimeComponent>(One.Entity);
        const anim::MotionMatchingState& Motion = Run.MotionMatching;
        WriteNumbers(
            Label("state").c_str(),
            {static_cast<f32>(Run.ActiveState), Run.StateLocalTimeSec, static_cast<f32>(Run.StateMovingClip),
             Run.LandingTimeSec, Run.CurrentTimeSec, Run.NormalizedPhase, Run.UpperBodyTimeSec, Run.BlinkTimerSec,
             Flag(Run.Inertialization.Active), Flag(Run.TurnAround.Active), Run.TurnAround.ElapsedSec,
             static_cast<f32>(std::max(0, Run.TurnAround.ClipIndex)), Run.TurnAround.ClipStartSec}
        );
        WriteNumbers(
            Label("motion_clip").c_str(),
            {Flag(Motion.Active), Flag(Motion.PlaysBlendSpace),
             // Only while it plays: the Rust engine keeps no clip that has stopped.
             Motion.Active ? static_cast<f32>(Motion.ClipIndex) : -1.0f, Motion.Active ? Motion.ClipTimeSec : 0.0f,
             static_cast<f32>(Motion.JumpCount), static_cast<f32>(Motion.SourceSwitchCount),
             static_cast<f32>(Motion.CurrentFrame), static_cast<f32>(Motion.LowerFoot)}
        );
        WriteNumbers(Label("motion_cost").c_str(), {Motion.LastCost});
        const anim::RootMotionDelta& Root = Run.PendingRootMotion;
        WriteNumbers(
            Label("root_motion").c_str(),
            {Flag(Root.Active), Root.LocalTranslationDelta.x, Root.LocalTranslationDelta.y,
             Root.LocalTranslationDelta.z, Root.YawDeltaRad, Flag(Root.HasClipTurn), Root.ClipTurnYawDeltaRad}
        );
        if (const auto* Foot = World.TryGet<anim::FootPlacementRuntimeComponent>(One.Entity)) {
            WriteNumbers(
                Label("feet").c_str(),
                {Flag(Foot->Active), Foot->Weight, Foot->PelvisHeightOffsetM, Foot->LeftFootGroundModelM.y,
                 Foot->RightFootGroundModelM.y, Foot->LeftFootModelNormal.x, Foot->LeftFootModelNormal.z,
                 Foot->RightFootModelNormal.x, Foot->RightFootModelNormal.z}
            );
        }
        if (const auto* Spring = World.TryGet<anim::SpringBoneRuntimeComponent>(One.Entity)) {
            std::vector<f32> Tails;
            for (const auto* Places : {&Spring->Simulation.CurrentTails, &Spring->Simulation.PreviousTails}) {
                for (const core::Vec3& Tail : *Places) {
                    Tails.insert(Tails.end(), {Tail.x, Tail.y, Tail.z});
                }
            }
            WriteNumbers(Label("springs").c_str(), Tails);
        }
        const auto& Shown = World.Get<anim::SkinnedMeshRuntimeComponent>(One.Entity);
        std::vector<f32> Morphs;
        for (const anim::ActiveMorphWeightEntry& Morph : Shown.MorphWeights) {
            Morphs.insert(Morphs.end(), {static_cast<f32>(Morph.MorphTargetIndex), Morph.Weight});
        }
        WriteNumbers(Label("morphs").c_str(), Morphs);
        std::vector<f32> Notifies;
        for (const anim::AnimationNotifyMessage& Notify : World.ReadMessages<anim::AnimationNotifyMessage>()) {
            if (World.Resolve(Notify.Source) == One.Entity) {
                Notifies.insert(
                    Notifies.end(),
                    {static_cast<f32>(Notify.EventName.GetText().size()), Notify.NormalizedPhase,
                     Notify.LocomotionSpeedMps}
                );
            }
        }
        WriteNumbers(Label("notifies").c_str(), Notifies);
        WriteMatrices(Label("model").c_str(), Shown.ModelSpaceMatrices);
    }
};

}  // namespace

int main(int Count, char** Arguments) {
    if (Count != 3) {
        return 2;
    }
    Stage Shown(Arguments[1]);
    Random Rng{77};
    for (i32 Tick = 0; Tick < std::atoi(Arguments[2]); ++Tick) {
        // A tool holds the world now and then.
        const bool Held = Tick > 0 && Rng.OneIn(150);
        if (!Held) {
            for (usize Index = 0; Index < Shown.Characters.size(); ++Index) {
                Shown.Move(Shown.Characters[Index], Index);
            }
        }
        Shown.RunTick(Held ? 0.0f : TickSec);
        for (const Character& One : Shown.Characters) {
            Shown.Write(One);
        }
    }
    Shown.Assets.Shutdown();
    Shown.Jobs.Shutdown();
}
