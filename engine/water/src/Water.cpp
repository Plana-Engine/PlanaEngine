#include "plana/water/Water.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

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
            .Describe("Key of the cooked .water.json, such as game://water/stream")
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

namespace {

using LoadFlowsWorld = world::SystemWorld<world::Reads<RiverComponent>, world::Writes<WaterService>>;

using MoveSeasWorld =
    world::SystemWorld<world::Reads<SeaComponent, world::FixedTime>, world::Writes<core::JobSystem, WaterService>>;

void MoveSeas(MoveSeasWorld& World) {
    WaterService& Water = World.GetResource<WaterService>();
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    std::vector<world::EntityId> Seas;
    World.Each<SeaComponent>([&](world::EntityId Entity, const SeaComponent& Sea) {
        Seas.push_back(Entity);
        Water.MoveSea(Entity, Sea, Time, World.GetResource<core::JobSystem>());
    });
    Water.ForgetSeasExcept(Seas);
}

void LoadFlows(LoadFlowsWorld& World) {
    WaterService& Water = World.GetResource<WaterService>();
    World.Each<RiverComponent>([&](world::EntityId, const RiverComponent& River) {
        if (River.Flow.IsSet()) {
            Water.Load(River.Flow);
        }
    });
}

using FloatBodiesWorld = world::SystemWorld<
    world::Reads<
        physics::RigidBodyComponent,
        physics::RagdollRuntimeComponent,
        RiverComponent,
        StillWaterComponent,
        SeaComponent,
        world::GlobalTransformComponent,
        WaterService>,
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

core::Result<asset::WaterFlowMap> ReadFlow(
    const platform::VirtualFileSystem& Files,
    const asset::AssetManager& Assets,
    const std::string& Path
) {
    const std::string Cooked = Assets.ResolveCookedPath(Path);
    if (Cooked.empty()) {
        return core::Fail(core::ErrorCode::NotFound, "it is not cooked");
    }
    const core::Result<std::vector<u8>> Bytes = Files.ReadBytes(Cooked);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    return asset::ReadWaterFlowMap(*Bytes);
}

[[nodiscard]] core::Vec3 ToLocal(const world::GlobalTransformComponent& Place, const core::WorldPosition64& Position) {
    return glm::inverse(Place.Rotation) * core::Vec3{Position.OffsetFrom(Place.Position)} / Place.Scale;
}

}  // namespace

void WaterService::Load(const core::WaterFlowPath& Flow) {
    if (const u64 Revision = Assets->GetManifestRevision(); Revision != ManifestRevision) {
        Flows.clear();
        ManifestRevision = Revision;
    }
    const auto [Slot, IsNew] = Flows.try_emplace(Flow.GetPath());
    if (!IsNew) {
        return;
    }
    core::Result<asset::WaterFlowMap> Map = ReadFlow(*Files, *Assets, Flow.GetPath());
    if (!Map) {
        PLANA_LOG_ERROR("The water flow '{}' could not be loaded: {}", Flow.GetPath(), Map.error().Message);
        return;
    }
    Slot->second = std::make_unique<const asset::WaterFlowMap>(std::move(*Map));
}

const asset::WaterFlowMap* WaterService::FindFlow(const core::WaterFlowPath& Flow) const {
    const auto Found = Flows.find(Flow.GetPath());
    return Found != Flows.end() ? Found->second.get() : nullptr;
}

void WaterService::MoveSea(
    world::EntityId Entity,
    const SeaComponent& Sea,
    const world::FixedTime& Time,
    core::JobSystem& Jobs
) {
    const f64 TimeSec = static_cast<f64>(Time.Tick) * Time.StepSec;
    auto Found = Seas.find(Entity);
    if (Found != Seas.end() && Found->second.Sea == Sea && Found->second.TimeSec == TimeSec) {
        return;
    }
    const bool Known = Found != Seas.end() && Found->second.Sea == Sea;
    if (!Known) {
        Found = Seas.insert_or_assign(Entity, MovingSea{.Sea = Sea, .Waves = SeaWaves(Sea)}).first;
    }
    MovingSea& Moving = Found->second;
    const f64 PassedSec = TimeSec - Moving.TimeSec;
    const bool FollowsLastTick = Known && PassedSec > 0.0 && PassedSec < 1.5 * Time.StepSec;
    if (FollowsLastTick) {
        Moving.TickBefore = std::move(Moving.Surface);
    } else {
        Moving.TickBefore.reset();
    }
    Moving.TimeSec = TimeSec;
    Jobs.Wait(Jobs.DispatchBatch(SeaSurface::PatchCount, [&Moving, TimeSec, PassedSec](u32 Patch) {
        SeaWavePatch& Waves = Moving.Surface.Patches[Patch];
        Waves = Moving.Waves.Simulate(Patch, TimeSec);
        constexpr u32 PatchesThatBreak = 2;  // the waves of the finest one are too short to leave foam
        if (Patch < PatchesThatBreak) {
            Waves.AddFoam(
                Moving.TickBefore ? &Moving.TickBefore->Patches[Patch] : nullptr,
                static_cast<f32>(PassedSec)
            );
        }
    }));
}

void WaterService::ForgetSeasExcept(std::span<const world::EntityId> Entities) {
    std::erase_if(Seas, [Entities](const auto& Sea) {
        return !std::ranges::contains(Entities, Sea.first);
    });
}

const SeaSurface* WaterService::FindSeaSurface(world::EntityId Entity) const {
    const auto Found = Seas.find(Entity);
    return Found != Seas.end() ? &Found->second.Surface : nullptr;
}

const SeaSurface* WaterService::FindSeaSurfaceTickBefore(world::EntityId Entity) const {
    const auto Found = Seas.find(Entity);
    return Found != Seas.end() && Found->second.TickBefore ? &*Found->second.TickBefore : nullptr;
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
                           bool HasWaves) {
        const WaterInfo Water{
            .Water = Entity,
            .Surface = Place.TransformPoint(LocalSurface),
            .DepthM = LocalDepthM * Place.Scale.y,
            .VelocityMps = Place.TransformVector(LocalVelocityMps),
            .Normal = Place.Rotation * LocalNormal,
            .HasWaves = HasWaves,
        };
        if (Position.Y < Water.Surface.Y - static_cast<f64>(Water.DepthM + BottomToleranceM)) {
            return;
        }
        if (!Nearest || std::abs(Water.Surface.Y - Position.Y) < std::abs(Nearest->Surface.Y - Position.Y)) {
            Nearest = Water;
        }
    };

    const WaterService& Service = World.GetResource<WaterService>();
    World.Each<RiverComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const RiverComponent& River, const world::GlobalTransformComponent& Place) {
            const asset::WaterFlowMap* const Flow = Service.FindFlow(River.Flow);
            if (Flow == nullptr) {
                return;
            }
            const core::Vec3 Local = ToLocal(Place, Position);
            if (const auto Sample = asset::SampleWaterFlow(*Flow, {Local.x, Local.z})) {
                const core::Vec3 Surface{Local.x, Sample->SurfaceHeightM, Local.z};
                const core::Vec3 Velocity{Sample->VelocityXzMps.x, 0.0f, Sample->VelocityXzMps.y};
                Offer(Entity, Place, Surface, Sample->DepthM, Velocity, core::Axis::Up, false);
            }
        }
    );
    World.Each<StillWaterComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const StillWaterComponent& Pool, const world::GlobalTransformComponent& Place) {
            const core::Vec3 Local = ToLocal(Place, Position);
            if (std::abs(Local.x) <= Pool.HalfExtentsXzM.x && std::abs(Local.z) <= Pool.HalfExtentsXzM.y) {
                const core::Vec3 Still{0.0f, 0.0f, 0.0f};
                Offer(Entity, Place, {Local.x, 0.0f, Local.z}, Pool.DepthM, Still, core::Axis::Up, false);
            }
        }
    );
    World.Each<SeaComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const SeaComponent& Sea, const world::GlobalTransformComponent& Place) {
            const SeaSurface* const Surface = Service.FindSeaSurface(Entity);
            const core::Vec3 Local = ToLocal(Place, Position);
            if (Surface == nullptr || std::abs(Local.x) > Sea.HalfExtentsXzM.x ||
                std::abs(Local.z) > Sea.HalfExtentsXzM.y) {
                return;
            }
            const SeaPoint Point = Surface->FindAt({Local.x, Local.z});
            const f32 HeightM = Point.OffsetM.y;
            const core::Vec3 Normal = glm::normalize(core::Vec3{-Point.Slope.x, 1.0f, -Point.Slope.y});
            Offer(Entity, Place, {Local.x, HeightM, Local.z}, Sea.DepthM + HeightM, Point.VelocityMps, Normal, true);
        }
    );
    return Nearest;
}

void RegisterWaterTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<RiverComponent>();
    TargetWorld.RegisterComponent<StillWaterComponent>();
    TargetWorld.RegisterComponent<SeaComponent>();
    TargetWorld.RegisterComponent<WaterSplashComponent>();
}

core::Result<void> AddWaterSystems(world::SystemScheduler& Systems, world::World& TargetWorld, WaterService& Water) {
    TargetWorld.SetService(Water);
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "water.load_flows",
             .Stage = world::SystemStage::Input,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &LoadFlows
        ),
        world::MakeSystem(
            {.Name = "water.move_seas",
             .Stage = world::SystemStage::Input,
             .After = {"water.load_flows"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &MoveSeas
        ),
        world::MakeSystem({.Name = "water.float_bodies", .Stage = world::SystemStage::PrePhysics}, &FloatBodies),
    });
}

}  // namespace plana::water
