#include "plana/games/showcase/magic_showcase/SpellCast.h"

#include <algorithm>
#include <utility>

#include "plana/anim/AnimationComponents.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/magic_showcase/SmoothRamp.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::games::showcase {

namespace {

// A bolt starts at this share of its average speed and gathers speed on the way.
constexpr f32 BoltStartSpeedRatio = 0.55f;
constexpr f32 BoltLookAheadRatio = 0.02f;

using CastWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, world::GlobalTransformComponent>,
    world::Writes<SpellCasterComponent, anim::HandIkComponent>>;
using BoltWorld =
    gameplay::GameWorld<world::Reads<world::FixedTime>, world::Writes<SpellBoltComponent, world::TransformComponent>>;

// The hands rise, draw back while the light gathers and push forward as the bolt leaves.
void PoseHands(anim::HandIkComponent& Hands, const SpellCasterComponent& Caster) {
    const f32 CastSec = Caster.TimeSec - Caster.FirstCastSec;
    const f32 AfterReleaseSec = CastSec - Caster.ReleaseSec;
    const f32 Raise = SmoothRamp(0.5f + (CastSec / Caster.HandRaiseSec));
    const f32 Lower = 1.0f - SmoothRamp((AfterReleaseSec - Caster.HandLowerDelaySec) / Caster.HandLowerSec);
    const f32 Draw = SmoothRamp(CastSec / Caster.ReleaseSec);
    const f32 Push = SmoothRamp(1.0f + (AfterReleaseSec / Caster.HandPushSec));
    const core::Vec3 Offset =
        core::Axis::Forward * ((Caster.HandPushM * Push) - (Caster.HandDrawM * Draw * (1.0f - Push)));
    Hands.RightTargetModelM = Caster.RightHandM + Offset;
    Hands.LeftTargetModelM = Caster.LeftHandM + Offset;
    Hands.Weight = Raise * Lower;
}

void CastSpells(CastWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<SpellCasterComponent, world::GlobalTransformComponent>(
        [&](world::EntityId /*Entity*/, SpellCasterComponent& Caster, const world::GlobalTransformComponent& Hand) {
            Caster.TimeSec += DeltaSec;
            if (auto* const Hands = World.TryGet<anim::HandIkComponent>(World.Resolve(Caster.Body))) {
                PoseHands(*Hands, Caster);
            }
            const auto* const Target = World.TryGet<world::GlobalTransformComponent>(World.Resolve(Caster.Target));
            if (Target == nullptr) {
                return;
            }
            const core::Vec3 ToTarget = Target->Position.ToCameraRelative(Hand.Position);
            const core::Quat Facing = core::RotationFacing(glm::normalize(ToTarget));
            if (!Caster.CastSpawned && Caster.TimeSec >= Caster.FirstCastSec) {
                Caster.CastSpawned = true;
                World.GetCommands().SpawnPrefab(Caster.Cast, {.Position = Hand.Position, .Rotation = Facing});
            }
            if (!Caster.BoltSpawned && Caster.TimeSec >= Caster.FirstCastSec + Caster.ReleaseSec) {
                Caster.BoltSpawned = true;
                world::PrefabSpawnOptions Options{.Position = Hand.Position, .Rotation = Facing};
                Options.SetRootComponent(
                    SpellBoltComponent{
                        .Impact = Caster.Impact,
                        .From = Hand.Position,
                        .To = Target->Position,
                        .DurationSec = glm::length(ToTarget) / Caster.BoltSpeedMps,
                        .ArcM = Caster.BoltArcM,
                    }
                );
                World.GetCommands().SpawnPrefab(Caster.Bolt, std::move(Options));
            }
        }
    );
}

[[nodiscard]] core::Vec3 PointOnPath(const core::Vec3& Path, f32 ArcM, f32 TimeRatio) {
    const f32 Along = TimeRatio * (BoltStartSpeedRatio + ((1.0f - BoltStartSpeedRatio) * TimeRatio));
    return (Path * Along) + (core::Axis::Up * (4.0f * Along * (1.0f - Along) * ArcM));
}

void FlyBolts(BoltWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<SpellBoltComponent>([&](world::EntityId Entity, SpellBoltComponent& Bolt) {
        if (Bolt.AgeSec >= Bolt.DurationSec) {
            return;
        }
        Bolt.AgeSec += DeltaSec;
        const f32 TimeRatio = std::min(Bolt.AgeSec / Bolt.DurationSec, 1.0f);
        const core::Vec3 Path = Bolt.To.ToCameraRelative(Bolt.From);
        const core::Vec3 Here = PointOnPath(Path, Bolt.ArcM, TimeRatio);
        const core::Vec3 Next = PointOnPath(Path, Bolt.ArcM, TimeRatio + BoltLookAheadRatio);
        world::TransformComponent Transform = World.Get<world::TransformComponent>(Entity);
        Transform.Position = Bolt.From.Translated(Here);
        Transform.Rotation = core::RotationFacing(glm::normalize(Next - Here));
        World.Set(Entity, Transform);
        if (TimeRatio >= 1.0f) {
            World.GetCommands().SpawnPrefab(
                Bolt.Impact,
                {.Position = Bolt.To, .Rotation = core::RotationFacing(-glm::normalize(Path))}
            );
            World.GetCommands().Despawn(Entity);
        }
    });
}

}  // namespace

const core::TypeDescriptor& SpellCasterComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SpellCasterComponent>("Showcase: casts a spell at its target once: cast, bolt, impact")
            .Field("Cast", &SpellCasterComponent::Cast)
            .Field("Bolt", &SpellCasterComponent::Bolt)
            .Field("Impact", &SpellCasterComponent::Impact)
            .Field("Target", &SpellCasterComponent::Target)
            .Field("Body", &SpellCasterComponent::Body)
            .Describe("Character whose hands follow the cast through its HandIk")
            .Field("FirstCastSec", &SpellCasterComponent::FirstCastSec)
            .Field("ReleaseSec", &SpellCasterComponent::ReleaseSec)
            .Describe("From the start of the cast until the bolt leaves")
            .Field("BoltSpeedMps", &SpellCasterComponent::BoltSpeedMps)
            .Field("BoltArcM", &SpellCasterComponent::BoltArcM)
            .Field("RightHandM", &SpellCasterComponent::RightHandM)
            .Describe("Where the right hand is held, in the body's model space")
            .Field("LeftHandM", &SpellCasterComponent::LeftHandM)
            .Field("HandRaiseSec", &SpellCasterComponent::HandRaiseSec)
            .Field("HandDrawM", &SpellCasterComponent::HandDrawM)
            .Describe("How far the hands draw back until the release")
            .Field("HandPushM", &SpellCasterComponent::HandPushM)
            .Describe("How far the hands push forward at the release")
            .Field("HandPushSec", &SpellCasterComponent::HandPushSec)
            .Field("HandLowerDelaySec", &SpellCasterComponent::HandLowerDelaySec)
            .Field("HandLowerSec", &SpellCasterComponent::HandLowerSec)
            .Field("TimeSec", &SpellCasterComponent::TimeSec)
            .ReadOnlyNotSaved()
            .Field("CastSpawned", &SpellCasterComponent::CastSpawned)
            .ReadOnlyNotSaved()
            .Field("BoltSpawned", &SpellCasterComponent::BoltSpawned)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SpellBoltComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SpellBoltComponent>("Showcase: a flying spell that spawns its impact where it arrives")
            .Field("Impact", &SpellBoltComponent::Impact)
            .Field("From", &SpellBoltComponent::From)
            .Field("To", &SpellBoltComponent::To)
            .Field("DurationSec", &SpellBoltComponent::DurationSec)
            .Field("ArcM", &SpellBoltComponent::ArcM)
            .Field("AgeSec", &SpellBoltComponent::AgeSec)
            .Build();
    return Descriptor;
}

void RegisterSpellCastComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<SpellCasterComponent>();
    Components.RegisterComponent<SpellBoltComponent>();
}

void RegisterSpellCastSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.cast_spells", .Stage = world::SystemStage::PrePhysics}, CastSpells);
    Systems.Add(
        {.Name = "showcase.fly_bolts",
         .Stage = world::SystemStage::PrePhysics,
         .After = {"showcase.cast_spells", "gameplay.root_motion_handoff"}},
        FlyBolts
    );
}

}  // namespace plana::games::showcase
