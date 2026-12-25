#include "plana/water/Water.h"

#include <cmath>
#include <utility>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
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
                    .WaterVelocityMps = Water->VelocityMps,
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

std::optional<WaterInfo> FindWater(const WaterWorld& World, const core::WorldPosition64& Position) {
    // The baked bottom is an average over each cell, so what lies on the real ground can be a little below it.
    constexpr f32 BottomToleranceM = 0.5f;
    std::optional<WaterInfo> Nearest;
    const auto Offer = [&](world::EntityId Entity,
                           const world::GlobalTransformComponent& Place,
                           const core::Vec3& LocalSurface,
                           f32 LocalDepthM,
                           const core::Vec2& LocalVelocityXzMps) {
        const WaterInfo Water{
            .Water = Entity,
            .Surface = Place.TransformPoint(LocalSurface),
            .DepthM = LocalDepthM * Place.Scale.y,
            .VelocityMps = Place.TransformVector({LocalVelocityXzMps.x, 0.0f, LocalVelocityXzMps.y}),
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
                Offer(Entity, Place, Surface, Sample->DepthM, Sample->VelocityXzMps);
            }
        }
    );
    World.Each<StillWaterComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const StillWaterComponent& Pool, const world::GlobalTransformComponent& Place) {
            const core::Vec3 Local = ToLocal(Place, Position);
            if (std::abs(Local.x) <= Pool.HalfExtentsXzM.x && std::abs(Local.z) <= Pool.HalfExtentsXzM.y) {
                Offer(Entity, Place, {Local.x, 0.0f, Local.z}, Pool.DepthM, {0.0f, 0.0f});
            }
        }
    );
    return Nearest;
}

void RegisterWaterTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<RiverComponent>();
    TargetWorld.RegisterComponent<StillWaterComponent>();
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
        world::MakeSystem({.Name = "water.float_bodies", .Stage = world::SystemStage::PrePhysics}, &FloatBodies),
    });
}

}  // namespace plana::water
