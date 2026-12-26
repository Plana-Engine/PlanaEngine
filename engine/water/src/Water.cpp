#include "plana/water/Water.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "WaterWriteKey.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::water {

const core::TypeDescriptor& RiverComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RiverComponent>("Running water baked over a terrain model; place it where the terrain is")
            .Field("Flow", &RiverComponent::Flow)
            .Describe("Key of the cooked .water.json, such as game://water/stream.water.json")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SeaShoreComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SeaShoreComponent>("A beach the waves of the sea run up; place it where its terrain is")
            .Field("Shore", &SeaShoreComponent::Shore)
            .Describe("Key of the cooked .shore.json, such as game://water/beach.shore.json")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& StillWaterComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<StillWaterComponent>("Water that does not run, with its surface at the entity's origin")
            .Field("HalfExtentsXzM", &StillWaterComponent::HalfExtentsXzM)
            .Describe("Half the size of the surface along the entity's X and Z")
            .Field("DepthM", &StillWaterComponent::DepthM)
            .Describe("From the surface down to the bottom")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RiverRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RiverRuntimeComponent>("The loaded flow of a river and what it wets").Build();
    return Descriptor;
}

const core::TypeDescriptor& SeaShoreRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SeaShoreRuntimeComponent>("The loaded beach").Build();
    return Descriptor;
}

const core::TypeDescriptor& SeaRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SeaRuntimeComponent>("The waves of the sea at this tick").Build();
    return Descriptor;
}

namespace {

using LoadFlowsWorld = world::SystemWorld<
    world::Reads<RiverComponent, SeaShoreComponent>,
    world::Writes<WaterService, RiverRuntimeComponent, SeaShoreRuntimeComponent>>;

void LoadFlows(LoadFlowsWorld& World) {
    WaterService& Files = World.GetResource<WaterService>();
    World.Each<RiverComponent, RiverRuntimeComponent>(
        [&](world::EntityId, const RiverComponent& River, RiverRuntimeComponent& Loaded) {
            WaterService::River Read = Files.Load(River.Flow);
            Loaded.Flow = std::move(Read.Flow);
            Loaded.Banks = std::move(Read.Banks);
        }
    );
    World.Each<SeaShoreComponent, SeaShoreRuntimeComponent>(
        [&](world::EntityId, const SeaShoreComponent& Beach, SeaShoreRuntimeComponent& Loaded) {
            Loaded.Map = Files.Load(Beach.Shore);
        }
    );
}

using MoveSeasWorld = world::SystemWorld<
    world::Reads<SeaComponent, SeaShoreRuntimeComponent, world::FixedTime>,
    world::Writes<core::JobSystem, SeaRuntimeComponent>>;

void MoveSea(
    const SeaComponent& Sea,
    SeaRuntimeComponent& Moving,
    const world::FixedTime& Time,
    core::JobSystem& Jobs
) {
    const f64 TimeSec = static_cast<f64>(Time.Tick) * Time.StepSec;
    if (Moving.Waves == nullptr || Moving.MadeFor != Sea) {
        Moving = {
            .MadeFor = Sea,
            .Waves = std::make_shared<const SeaWaves>(Sea),
            .ShoreWaves = ShoreWaveTrain::From(Sea),
        };
    }
    if (Moving.Surface != nullptr && Moving.Surface->TimeSec == TimeSec) {
        return;
    }
    const f64 PassedSec = Moving.Surface != nullptr ? TimeSec - Moving.Surface->TimeSec : 0.0;
    const bool FollowsLastTick = PassedSec > 0.0 && PassedSec < 1.5 * Time.StepSec;
    Moving.TickBefore = FollowsLastTick ? std::move(Moving.Surface) : nullptr;
    const auto Surface = std::make_shared<SeaSurface>();
    Surface->TimeSec = TimeSec;
    Jobs.Wait(Jobs.DispatchBatch(SeaSurface::PatchCount, [&Moving, &Surface, TimeSec, PassedSec](u32 Patch) {
        SeaWavePatch& Waves = Surface->Patches[Patch];
        Waves = Moving.Waves->Simulate(Patch, TimeSec);
        constexpr u32 PatchesThatBreak = 2;  // the waves of the finest one are too short to leave foam
        if (Patch < PatchesThatBreak) {
            Waves.AddFoam(
                Moving.TickBefore != nullptr ? &Moving.TickBefore->Patches[Patch] : nullptr,
                static_cast<f32>(PassedSec)
            );
        }
    }));
    Moving.Surface = Surface;
}

void MoveSeas(MoveSeasWorld& World) {
    const world::EntityRef Beach =
        World.MakeRef(World.Find<SeaShoreRuntimeComponent>([](world::EntityId, const SeaShoreRuntimeComponent& Shore) {
            return Shore.Map != nullptr;
        }));
    World.Each<SeaComponent, SeaRuntimeComponent>(
        [&](world::EntityId, const SeaComponent& Sea, SeaRuntimeComponent& Moving) {
            MoveSea(Sea, Moving, World.GetResource<world::FixedTime>(), World.GetResource<core::JobSystem>());
            Moving.Beach = Beach;
        }
    );
}

using FloatBodiesWorld = world::SystemWorld<
    world::Reads<
        physics::RigidBodyComponent,
        physics::RagdollRuntimeComponent,
        RiverRuntimeComponent,
        StillWaterComponent,
        SeaComponent,
        SeaRuntimeComponent,
        SeaShoreRuntimeComponent,
        world::GlobalTransformComponent>,
    world::Writes<>,
    world::Sends<physics::BodyBuoyancyRequest>>;

void FloatBodies(FloatBodiesWorld& World) {
    const auto Float = [&](world::EntityId Entity, const world::GlobalTransformComponent& Place) {
        if (const std::optional<WaterInfo> Water = FindWater(World, Place.Position)) {
            World.SendRequest(
                physics::BodyBuoyancyRequest{
                    .Target = World.MakeRef(Entity),
                    .WaterSurface = Water->Surface,
                    .WaterNormal = Water->Normal,
                    .WaterVelocityMps = Water->VelocityMps,
                    .WaterHasWaves = Water->HasWaves,
                }
            );
        }
    };
    World.Each<physics::RigidBodyComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const physics::RigidBodyComponent& Body,
            const world::GlobalTransformComponent& Place) {
            if (Body.MotionKind == physics::BodyMotionKind::Dynamic) {
                Float(Entity, Place);
            }
        }
    );
    World.Each<physics::RagdollRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const physics::RagdollRuntimeComponent& Ragdoll,
            const world::GlobalTransformComponent& Place) {
            if (Ragdoll.IsPhysicsActive()) {
                Float(Entity, Place);
            }
        }
    );
}

template <typename MapType>
core::Result<MapType> ReadCooked(
    const platform::VirtualFileSystem& Files,
    const asset::AssetManager& Assets,
    const std::string& Path,
    core::Result<MapType> (*Read)(std::span<const u8>)
) {
    const std::string Cooked = Assets.ResolveCookedPath(Path);
    if (Cooked.empty()) {
        return core::Fail(core::ErrorCode::NotFound, "it is not cooked");
    }
    const core::Result<std::vector<u8>> Bytes = Files.ReadBytes(Cooked);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    return Read(*Bytes);
}

[[nodiscard]] core::Vec3 ToLocal(const world::GlobalTransformComponent& Place, const core::WorldPosition64& Position) {
    return glm::inverse(Place.Rotation) * core::Vec3{Position.OffsetFrom(Place.Position)} / Place.Scale;
}

struct MovingShore {
    ShoreWater Water;
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};  // of the water the shore waves carry, in the space of the beach
    core::Vec2 Slope{0.0f, 0.0f};
};

// Empty where the sea is open.
[[nodiscard]] std::optional<MovingShore> FindMovingShore(
    const asset::SeaShoreMap& Shore,
    const world::GlobalTransformComponent& ShorePlace,
    const ShoreWaveTrain& Waves,
    const core::WorldPosition64& Position,
    f64 SeaLevelY,
    f64 TimeSec
) {
    const core::Vec3 Local = ToLocal(ShorePlace, Position);
    const f32 LevelM = static_cast<f32>(SeaLevelY - ShorePlace.Position.Y);
    const auto FindAt = [&](const core::Vec2& AsideM, f64 LaterSec) {
        return FindShoreWater(Shore, Waves, core::Vec2{Local.x, Local.z} + AsideM, LevelM, TimeSec + LaterSec);
    };
    const std::optional<ShoreWater> Now = FindAt({0.0f, 0.0f}, 0.0);
    if (!Now) {
        return std::nullopt;
    }
    MovingShore Out{.Water = *Now};
    constexpr f32 StepM = 0.1f;
    constexpr f32 StepSec = 0.05f;
    const std::optional<ShoreWater> AlongX = FindAt({StepM, 0.0f}, 0.0);
    const std::optional<ShoreWater> AlongZ = FindAt({0.0f, StepM}, 0.0);
    const std::optional<ShoreWater> Later = FindAt({0.0f, 0.0f}, static_cast<f64>(StepSec));
    if (!AlongX || !AlongZ || !Later || !Now->IsWet()) {
        return Out;
    }
    const f32 HeightM = Now->SurfaceHeightM(0.0f);
    if (Now->SheetHeightM > Now->HeightM) {
        Out.VelocityMps =
            core::Vec3{Now->TravelXz.x, 0.0f, Now->TravelXz.y} * ((Later->RunUpM - Now->RunUpM) / StepSec);
    } else {
        constexpr f32 GravityMps2 = 9.81f;
        constexpr f32 LeastDepthM = 0.05f;
        const f32 AlongMps = HeightM * std::sqrt(GravityMps2 / std::max(Now->DepthM, LeastDepthM));
        Out.VelocityMps = {
            Now->TravelXz.x * AlongMps,
            (Later->SurfaceHeightM(0.0f) - HeightM) / StepSec,
            Now->TravelXz.y * AlongMps,
        };
    }
    if (AlongX->IsWet() && AlongZ->IsWet()) {
        Out.Slope = core::Vec2{AlongX->SurfaceHeightM(0.0f), AlongZ->SurfaceHeightM(0.0f)} / StepM - HeightM / StepM;
    }
    return Out;
}

}  // namespace

void WaterService::ForgetOldFiles() {
    if (const u64 Revision = Assets->GetManifestRevision(); Revision != ManifestRevision) {
        Rivers.clear();
        Shores.clear();
        ManifestRevision = Revision;
    }
}

WaterService::River WaterService::Load(const core::WaterFlowPath& Flow) {
    ForgetOldFiles();
    const auto [Slot, IsNew] = Rivers.try_emplace(Flow.GetPath());
    if (!IsNew || !Flow.IsSet()) {
        return Slot->second;
    }
    core::Result<asset::WaterFlowMap> Map = ReadCooked(*Files, *Assets, Flow.GetPath(), &asset::ReadWaterFlowMap);
    if (!Map) {
        PLANA_LOG_ERROR("The water flow '{}' could not be loaded: {}", Flow.GetPath(), Map.error().Message);
        return Slot->second;
    }
    if (std::optional<asset::RiverBanks> Banks = asset::FindRiverBanks(*Map)) {
        Slot->second.Banks = std::make_shared<const asset::RiverBanks>(std::move(*Banks));
    }
    Slot->second.Flow = std::make_shared<const asset::WaterFlowMap>(std::move(*Map));
    return Slot->second;
}

std::shared_ptr<const asset::SeaShoreMap> WaterService::Load(const core::SeaShorePath& Shore) {
    ForgetOldFiles();
    const auto [Slot, IsNew] = Shores.try_emplace(Shore.GetPath());
    if (!IsNew || !Shore.IsSet()) {
        return Slot->second;
    }
    core::Result<asset::SeaShoreMap> Map = ReadCooked(*Files, *Assets, Shore.GetPath(), &asset::ReadSeaShoreMap);
    if (!Map) {
        PLANA_LOG_ERROR("The sea shore '{}' could not be loaded: {}", Shore.GetPath(), Map.error().Message);
        return Slot->second;
    }
    Slot->second = std::make_shared<const asset::SeaShoreMap>(std::move(*Map));
    return Slot->second;
}

std::optional<WaterInfo> FindWater(const WaterWorld& World, const core::WorldPosition64& Position) {
    // The baked bottom is an average over each cell, so what lies on the real ground can be a little below it.
    constexpr f32 BottomToleranceM = 0.5f;
    std::optional<WaterInfo> Nearest;
    const auto Offer = [&](world::EntityId Entity,
                           const world::GlobalTransformComponent& Place,
                           const core::Vec3& LocalSurface,
                           f32 LocalDepthM,
                           const core::Vec3& LocalVelocityMps,
                           const core::Vec3& LocalNormal,
                           bool HasWaves,
                           f32 Breaking) {
        const WaterInfo Water{
            .Water = Entity,
            .Surface = Place.TransformPoint(LocalSurface),
            .DepthM = LocalDepthM * Place.Scale.y,
            .VelocityMps = Place.TransformVector(LocalVelocityMps),
            .Normal = Place.Rotation * LocalNormal,
            .HasWaves = HasWaves,
            .Breaking = Breaking,
        };
        if (Position.Y < Water.Surface.Y - static_cast<f64>(Water.DepthM + BottomToleranceM)) {
            return;
        }
        if (!Nearest || std::abs(Water.Surface.Y - Position.Y) < std::abs(Nearest->Surface.Y - Position.Y)) {
            Nearest = Water;
        }
    };

    World.Each<RiverRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const RiverRuntimeComponent& River, const world::GlobalTransformComponent& Place) {
            if (River.Flow == nullptr) {
                return;
            }
            const core::Vec3 Local = ToLocal(Place, Position);
            if (const auto Sample = asset::SampleWaterFlow(*River.Flow, {Local.x, Local.z})) {
                const core::Vec3 Surface{Local.x, Sample->SurfaceHeightM, Local.z};
                const f32 SpeedMps = glm::length(Sample->VelocityXzMps);
                const f32 Breaking = glm::smoothstep(0.25f, 0.7f, Sample->Foam) * glm::smoothstep(1.0f, 2.4f, SpeedMps);
                const core::Vec3 Velocity{Sample->VelocityXzMps.x, 0.0f, Sample->VelocityXzMps.y};
                Offer(Entity, Place, Surface, Sample->DepthM, Velocity, core::Axis::Up, false, Breaking);
            }
        }
    );
    World.Each<StillWaterComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const StillWaterComponent& Pool, const world::GlobalTransformComponent& Place) {
            const core::Vec3 Local = ToLocal(Place, Position);
            if (std::abs(Local.x) <= Pool.HalfExtentsXzM.x && std::abs(Local.z) <= Pool.HalfExtentsXzM.y) {
                const core::Vec3 Still{0.0f, 0.0f, 0.0f};
                Offer(Entity, Place, {Local.x, 0.0f, Local.z}, Pool.DepthM, Still, core::Axis::Up, false, 0.0f);
            }
        }
    );
    World.Each<SeaComponent, SeaRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const SeaComponent& Sea,
            const SeaRuntimeComponent& Moving,
            const world::GlobalTransformComponent& Place) {
            const core::Vec3 Local = ToLocal(Place, Position);
            if (Moving.Surface == nullptr || std::abs(Local.x) > Sea.HalfExtentsXzM.x ||
                std::abs(Local.z) > Sea.HalfExtentsXzM.y) {
                return;
            }
            const auto* const Shore = World.TryGet<SeaShoreRuntimeComponent>(Moving.Beach);
            const auto* const ShorePlace = World.TryGet<world::GlobalTransformComponent>(Moving.Beach);
            const std::optional<MovingShore> Ashore = Shore != nullptr && Shore->Map != nullptr && ShorePlace != nullptr
                ? FindMovingShore(
                      *Shore->Map,
                      *ShorePlace,
                      Moving.ShoreWaves,
                      Position,
                      Place.Position.Y,
                      Moving.Surface->TimeSec
                  )
                : std::nullopt;
            if (Ashore && !Ashore->Water.IsWet()) {
                return;
            }
            const SeaPoint Point = Moving.Surface->FindAt(
                {Local.x, Local.z},
                Ashore ? WindWavesLeft(Ashore->Water.DepthM) : core::Vec3{1.0f}
            );
            core::Vec3 SurfaceM{Local.x, Point.OffsetM.y, Local.z};
            f32 DepthM = Sea.DepthM;
            core::Vec3 VelocityMps = Point.VelocityMps;
            core::Vec3 Climb{-Point.Slope.x, 1.0f, -Point.Slope.y};
            if (Ashore) {
                const core::Quat ToSea = glm::inverse(Place.Rotation) * ShorePlace->Rotation;
                SurfaceM.y = Ashore->Water.SurfaceHeightM(Point.OffsetM.y);
                DepthM = Ashore->Water.DepthM;
                VelocityMps += ToSea * Ashore->VelocityMps;
                Climb -= ToSea * core::Vec3{Ashore->Slope.x, 0.0f, Ashore->Slope.y};
            }
            Offer(
                Entity,
                Place,
                SurfaceM,
                DepthM + SurfaceM.y,
                VelocityMps,
                glm::normalize(Climb),
                true,
                Ashore ? Ashore->Water.Breaking : 0.0f
            );
        }
    );
    return Nearest;
}

void RegisterWaterTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<RiverComponent>();
    TargetWorld.RegisterComponent<RiverRuntimeComponent>();
    TargetWorld.RegisterComponent<StillWaterComponent>();
    TargetWorld.RegisterComponent<SeaComponent>();
    TargetWorld.RegisterComponent<SeaRuntimeComponent>();
    TargetWorld.RegisterComponent<SeaShoreComponent>();
    TargetWorld.RegisterComponent<SeaShoreRuntimeComponent>();
    TargetWorld.RegisterComponent<WaterSplashComponent>();
    TargetWorld.RegisterComponent<WaterSprayComponent>();
}

core::Result<void> AddWaterSystems(world::SystemScheduler& Systems, world::World& TargetWorld, WaterService& Water) {
    TargetWorld.SetService(Water);
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "water.load_flows",
             .Stage = world::SystemStage::Input,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &LoadFlows,
            WaterWrite
        ),
        world::MakeSystem(
            {.Name = "water.move_seas",
             .Stage = world::SystemStage::Input,
             .After = {"water.load_flows"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &MoveSeas,
            WaterWrite
        ),
        world::MakeSystem({.Name = "water.float_bodies", .Stage = world::SystemStage::PrePhysics}, &FloatBodies),
    });
}

}  // namespace plana::water
