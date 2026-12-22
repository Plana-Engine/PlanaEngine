// PhysicsWorld queries: navigation geometry, collision layers, raycasts, sweeps and overlaps.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

bool IsNavigationGeometry(const TrackedBodyRecord& Record) noexcept {
    return Record.Owner == BodyOwnerKind::StandaloneCollider && !Record.IsSensor &&
        Record.MotionKind == BodyMotionKind::Static;
}

NavigationGeometry PhysicsWorld::CollectNavigationGeometry() const {
    NavigationGeometry Geometry;
    if (!IsInitialized()) {
        return Geometry;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    std::vector<JPH::BodyID> Bodies;
    core::DVec3 Lowest{std::numeric_limits<f64>::max()};
    core::DVec3 Highest{std::numeric_limits<f64>::lowest()};
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (!IsNavigationGeometry(Record)) {
            continue;
        }
        const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Record.BodyId);
        if (!Lock.Succeeded()) {
            continue;
        }
        Bodies.push_back(Record.BodyId);
        const core::DVec3 Center = FromJoltRVec3(Lock.GetBody().GetCenterOfMassPosition()).ToDVec3();
        Lowest = glm::min(Lowest, Center);
        Highest = glm::max(Highest, Center);
    }
    if (Bodies.empty()) {
        return Geometry;
    }
    const core::DVec3 Snapped = glm::round((Lowest + Highest) * 0.5 / NavigationGeometry::NavigationOriginGridM) *
        NavigationGeometry::NavigationOriginGridM;
    Geometry.Origin = core::WorldPosition64{Snapped};

    constexpr i32 BatchTriangles = JPH::Shape::cGetTrianglesMinTrianglesRequested;
    std::array<JPH::Float3, static_cast<usize>(BatchTriangles) * 3> Batch{};
    for (const JPH::BodyID BodyId : Bodies) {
        const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), BodyId);
        if (!Lock.Succeeded()) {
            continue;
        }
        const JPH::Body& Body = Lock.GetBody();
        const JPH::TransformedShape Whole = Body.GetTransformedShape();
        JPH::AABox Bounds = Whole.GetWorldSpaceBounds();
        Bounds.ExpandBy(JPH::Vec3::sReplicate(0.01f));
        JPH::AllHitCollisionCollector<JPH::TransformedShapeCollector> Leaves;
        Whole.CollectTransformedShapes(Bounds, Leaves);
        const JPH::RVec3 Base = Body.GetCenterOfMassPosition();
        const core::DVec3 CenterOffset = FromJoltRVec3(Base).OffsetFrom(Geometry.Origin);
        for (const JPH::TransformedShape& Leaf : Leaves.mHits) {
            JPH::Shape::GetTrianglesContext Context{};
            Leaf.GetTrianglesStart(Context, Bounds, Base);
            while (true) {
                const i32 Count = Leaf.GetTrianglesNext(Context, BatchTriangles, Batch.data());
                if (Count == 0) {
                    break;
                }
                for (usize Vertex = 0; Vertex < static_cast<usize>(Count) * 3; ++Vertex) {
                    const JPH::Float3& Corner = Batch[Vertex];
                    Geometry.Triangles.emplace_back(CenterOffset + core::DVec3{Corner.x, Corner.y, Corner.z});
                }
            }
        }
    }
    return Geometry;
}

u32 PhysicsWorld::LayerBit(core::StringId Layer) const {
    return Impl ? Impl->ResolveLayerBit(Layer) : 0u;
}

u32 PhysicsWorld::LayerMask(std::initializer_list<core::StringId> Layers) const {
    return LayerMask(std::span<const core::StringId>(Layers.begin(), Layers.size()));
}

u32 PhysicsWorld::LayerMask(std::span<const core::StringId> Layers) const {
    if (!Impl) {
        return 0u;
    }
    u32 Mask = 0u;
    for (const core::StringId Layer : Layers) {
        Mask |= Impl->ResolveLayerBit(Layer);
    }
    return Mask;
}

RaycastHit PhysicsWorld::RaycastClosest(const RaycastQuery& Query) const {
    RaycastHit Out{};
    if (!IsInitialized() || !std::isfinite(Query.MaxDistance) || Query.MaxDistance <= 0.0 ||
        !IsFiniteWorldPosition(Query.Origin) || !IsFiniteVec3(Query.Direction)) {
        return Out;
    }

    const f32 DirectionLengthSquared = glm::dot(Query.Direction, Query.Direction);
    if (!std::isfinite(DirectionLengthSquared) || DirectionLengthSquared <= 1e-12f) {
        return Out;
    }
    const f64 SafeMaxDistance = std::min(Query.MaxDistance, 1.0e6);
    const core::Vec3 UnitDirection = Query.Direction / std::sqrt(DirectionLengthSquared);
    const core::Vec3 ScaledDirection = UnitDirection * static_cast<f32>(SafeMaxDistance);

    const JPH::RRayCast Ray(ToJoltRVec3(Query.Origin), ToJoltVec3(ScaledDirection));
    JPH::RayCastResult HitResult{};

    const JoltSimulationState& Sim = *Impl->Sim;
    const MaskedObjectLayerFilter LayerFilter(Query.Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Query.Filter);

    if (!Sim.JoltSystem.GetNarrowPhaseQuery()
             .CastRay(Ray, HitResult, JPH::BroadPhaseLayerFilter{}, LayerFilter, BodyFilter)) {
        return Out;
    }

    Out.Hit = true;
    Out.Fraction = static_cast<f64>(HitResult.mFraction);
    Out.Distance = Out.Fraction * SafeMaxDistance;
    Out.Position = FromJoltRVec3(Ray.GetPointOnRay(HitResult.mFraction));

    const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), HitResult.mBodyID);
    if (Lock.Succeeded()) {
        const JPH::Body& HitBody = Lock.GetBody();
        Out.Entity = world::EntityId::Unpack64(HitBody.GetUserData());
        Out.Normal = FromJoltVec3(
            HitBody.GetWorldSpaceSurfaceNormal(HitResult.mSubShapeID2, Ray.GetPointOnRay(HitResult.mFraction))
        );
        Out.Surface = Sim.ResolveSubShapeSurface(HitBody, HitResult.mSubShapeID2);
        Out.Layer = Impl->CompiledLayers.NameFromObjectLayer(HitBody.GetObjectLayer());
        Out.IsSensor = HitBody.IsSensor();
    }
    return Out;
}

std::vector<RaycastHit> PhysicsWorld::RaycastAll(const RaycastQuery& Query) const {
    std::vector<RaycastHit> Hits;
    if (!IsInitialized() || !std::isfinite(Query.MaxDistance) || Query.MaxDistance <= 0.0 ||
        !IsFiniteWorldPosition(Query.Origin) || !IsFiniteVec3(Query.Direction)) {
        return Hits;
    }

    const f32 DirectionLengthSquared = glm::dot(Query.Direction, Query.Direction);
    if (!std::isfinite(DirectionLengthSquared) || DirectionLengthSquared <= 1e-12f) {
        return Hits;
    }
    const f64 SafeMaxDistance = std::min(Query.MaxDistance, 1.0e6);
    const core::Vec3 UnitDirection = Query.Direction / std::sqrt(DirectionLengthSquared);
    const core::Vec3 ScaledDirection = UnitDirection * static_cast<f32>(SafeMaxDistance);

    const JPH::RRayCast Ray(ToJoltRVec3(Query.Origin), ToJoltVec3(ScaledDirection));
    JPH::RayCastSettings RaySettings{};
    RaySettings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> Collector;

    const JoltSimulationState& Sim = *Impl->Sim;
    const MaskedObjectLayerFilter LayerFilter(Query.Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Query.Filter);

    Sim.JoltSystem.GetNarrowPhaseQuery()
        .CastRay(Ray, RaySettings, Collector, JPH::BroadPhaseLayerFilter{}, LayerFilter, BodyFilter);

    Hits.reserve(Collector.mHits.size());
    for (const JPH::RayCastResult& Entry : Collector.mHits) {
        RaycastHit Item{};
        Item.Hit = true;
        Item.Fraction = static_cast<f64>(Entry.mFraction);
        Item.Distance = Item.Fraction * SafeMaxDistance;
        Item.Position = FromJoltRVec3(Ray.GetPointOnRay(Entry.mFraction));

        const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Entry.mBodyID);
        if (Lock.Succeeded()) {
            const JPH::Body& HitBody = Lock.GetBody();
            Item.Entity = world::EntityId::Unpack64(HitBody.GetUserData());
            Item.Normal = FromJoltVec3(
                HitBody.GetWorldSpaceSurfaceNormal(Entry.mSubShapeID2, Ray.GetPointOnRay(Entry.mFraction))
            );
            Item.Surface = Sim.ResolveSubShapeSurface(HitBody, Entry.mSubShapeID2);
            Item.Layer = Impl->CompiledLayers.NameFromObjectLayer(HitBody.GetObjectLayer());
            Item.IsSensor = HitBody.IsSensor();
        }
        Hits.push_back(Item);
    }
    std::ranges::sort(Hits, [](const RaycastHit& Lhs, const RaycastHit& Rhs) {
        if (Lhs.Fraction != Rhs.Fraction) {
            return Lhs.Fraction < Rhs.Fraction;
        }
        return Lhs.Entity < Rhs.Entity;
    });
    return Hits;
}

namespace {

[[nodiscard]] SweepHit BuildSweepHit(
    const JoltSimulationState& Sim,
    const CompiledPhysicsLayers& Layers,
    const core::WorldPosition64& Start,
    const core::DVec3& Delta,
    const JPH::ShapeCastResult& Result
) {
    SweepHit Out{};
    Out.Hit = true;
    Out.Fraction = static_cast<f64>(Result.mFraction);
    Out.CentroidAtHit = Start.Translated(Delta * Out.Fraction);
    Out.ContactPoint = FromJoltRVec3(ToJoltRVec3(Start) + JPH::RVec3(Result.mContactPointOn2));
    Out.Normal = FromJoltVec3(-Result.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY()));

    const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Result.mBodyID2);
    if (Lock.Succeeded()) {
        const JPH::Body& HitBody = Lock.GetBody();
        Out.Entity = world::EntityId::Unpack64(HitBody.GetUserData());
        Out.Surface = Sim.ResolveSubShapeSurface(HitBody, Result.mSubShapeID2);
        Out.Layer = Layers.NameFromObjectLayer(HitBody.GetObjectLayer());
        Out.IsSensor = HitBody.IsSensor();
    }
    return Out;
}

[[nodiscard]] SweepHit SweepShapeClosest(
    const PhysicsWorld::ImplState& State,
    const JPH::Shape& ProbeShape,
    const JPH::RMat44& StartTransform,
    const core::WorldPosition64& Start,
    const core::WorldPosition64& End,
    const PhysicsQueryFilter& Filter
) {
    const core::DVec3 Delta = glm::clamp(End.OffsetFrom(Start), core::DVec3{-1.0e5}, core::DVec3{1.0e5});
    const JPH::Vec3 SweepVector(static_cast<f32>(Delta.x), static_cast<f32>(Delta.y), static_cast<f32>(Delta.z));
    const JPH::RShapeCast Cast(&ProbeShape, JPH::Vec3::sReplicate(1.0f), StartTransform, SweepVector);
    JPH::ShapeCastSettings CastSettings{};
    CastSettings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
    CastSettings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> Collector;

    const JoltSimulationState& Sim = *State.Sim;
    const MaskedObjectLayerFilter LayerFilter(Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Filter);
    Sim.JoltSystem.GetNarrowPhaseQuery().CastShape(
        Cast,
        CastSettings,
        ToJoltRVec3(Start),
        Collector,
        JPH::BroadPhaseLayerFilter{},
        LayerFilter,
        BodyFilter
    );
    if (!Collector.HadHit()) {
        return SweepHit{};
    }
    return BuildSweepHit(Sim, State.CompiledLayers, Start, Delta, Collector.mHit);
}

[[nodiscard]] std::vector<SweepHit> SweepShapeAll(
    const PhysicsWorld::ImplState& State,
    const JPH::Shape& ProbeShape,
    const JPH::RMat44& StartTransform,
    const core::WorldPosition64& Start,
    const core::WorldPosition64& End,
    const PhysicsQueryFilter& Filter
) {
    const core::DVec3 Delta = glm::clamp(End.OffsetFrom(Start), core::DVec3{-1.0e5}, core::DVec3{1.0e5});
    const JPH::Vec3 SweepVector(static_cast<f32>(Delta.x), static_cast<f32>(Delta.y), static_cast<f32>(Delta.z));
    const JPH::RShapeCast Cast(&ProbeShape, JPH::Vec3::sReplicate(1.0f), StartTransform, SweepVector);
    JPH::ShapeCastSettings CastSettings{};
    CastSettings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
    CastSettings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AllHitCollisionCollector<JPH::CastShapeCollector> Collector;

    const JoltSimulationState& Sim = *State.Sim;
    const MaskedObjectLayerFilter LayerFilter(Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Filter);
    Sim.JoltSystem.GetNarrowPhaseQuery().CastShape(
        Cast,
        CastSettings,
        ToJoltRVec3(Start),
        Collector,
        JPH::BroadPhaseLayerFilter{},
        LayerFilter,
        BodyFilter
    );

    std::vector<SweepHit> RawHits;
    RawHits.reserve(Collector.mHits.size());
    for (const JPH::ShapeCastResult& Entry : Collector.mHits) {
        SweepHit Item = BuildSweepHit(Sim, State.CompiledLayers, Start, Delta, Entry);
        if (Item.Entity.IsValid()) {
            RawHits.push_back(Item);
        }
    }
    std::ranges::sort(RawHits, [](const SweepHit& Lhs, const SweepHit& Rhs) {
        if (Lhs.Fraction != Rhs.Fraction) {
            return Lhs.Fraction < Rhs.Fraction;
        }
        if (Lhs.Entity != Rhs.Entity) {
            return Lhs.Entity < Rhs.Entity;
        }
        if (Lhs.ContactPoint.X != Rhs.ContactPoint.X) {
            return Lhs.ContactPoint.X < Rhs.ContactPoint.X;
        }
        if (Lhs.ContactPoint.Y != Rhs.ContactPoint.Y) {
            return Lhs.ContactPoint.Y < Rhs.ContactPoint.Y;
        }
        return Lhs.ContactPoint.Z < Rhs.ContactPoint.Z;
    });

    std::vector<SweepHit> Deduped;
    Deduped.reserve(RawHits.size());
    for (const SweepHit& Item : RawHits) {
        const bool AlreadySeen = std::ranges::any_of(Deduped, [&](const SweepHit& Existing) {
            return Existing.Entity == Item.Entity;
        });
        if (!AlreadySeen) {
            Deduped.push_back(Item);
        }
    }
    return Deduped;
}

[[nodiscard]] std::vector<OverlapHit> OverlapShapeAll(
    const PhysicsWorld::ImplState& State,
    const JPH::Shape& ProbeShape,
    const JPH::RMat44& ShapeTransform,
    const core::WorldPosition64& BasePosition,
    const PhysicsQueryFilter& Filter
) {
    JPH::CollideShapeSettings Settings{};
    Settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> Collector;

    const JoltSimulationState& Sim = *State.Sim;
    const JPH::RVec3 BaseOffset = ToJoltRVec3(BasePosition);
    const MaskedObjectLayerFilter LayerFilter(Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Filter);
    Sim.JoltSystem.GetNarrowPhaseQuery().CollideShape(
        &ProbeShape,
        JPH::Vec3::sReplicate(1.0f),
        ShapeTransform,
        Settings,
        BaseOffset,
        Collector,
        JPH::BroadPhaseLayerFilter{},
        LayerFilter,
        BodyFilter
    );

    std::vector<OverlapHit> RawHits;
    RawHits.reserve(Collector.mHits.size());
    for (const JPH::CollideShapeResult& Result : Collector.mHits) {
        const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Result.mBodyID2);
        if (!Lock.Succeeded()) {
            continue;
        }
        const JPH::Body& HitBody = Lock.GetBody();
        const world::EntityId Entity = world::EntityId::Unpack64(HitBody.GetUserData());
        if (!Entity.IsValid()) {
            continue;
        }
        RawHits.push_back(
            OverlapHit{
                .Entity = Entity,
                .ContactPoint = FromJoltRVec3(BaseOffset + JPH::RVec3(Result.mContactPointOn2)),
                .PenetrationNormal = FromJoltVec3(-Result.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY())),
                .PenetrationDepthM = Result.mPenetrationDepth,
                .Surface = Sim.ResolveSubShapeSurface(HitBody, Result.mSubShapeID2),
                .Layer = State.CompiledLayers.NameFromObjectLayer(HitBody.GetObjectLayer()),
                .IsSensor = HitBody.IsSensor(),
            }
        );
    }

    std::ranges::sort(RawHits, [](const OverlapHit& Lhs, const OverlapHit& Rhs) {
        if (Lhs.Entity != Rhs.Entity) {
            return Lhs.Entity < Rhs.Entity;
        }
        if (Lhs.PenetrationDepthM != Rhs.PenetrationDepthM) {
            return Lhs.PenetrationDepthM > Rhs.PenetrationDepthM;
        }
        if (Lhs.ContactPoint.X != Rhs.ContactPoint.X) {
            return Lhs.ContactPoint.X < Rhs.ContactPoint.X;
        }
        if (Lhs.ContactPoint.Y != Rhs.ContactPoint.Y) {
            return Lhs.ContactPoint.Y < Rhs.ContactPoint.Y;
        }
        return Lhs.ContactPoint.Z < Rhs.ContactPoint.Z;
    });

    std::vector<OverlapHit> Deduped;
    Deduped.reserve(RawHits.size());
    for (const OverlapHit& Item : RawHits) {
        if (Deduped.empty() || Deduped.back().Entity != Item.Entity) {
            Deduped.push_back(Item);
        }
    }
    return Deduped;
}

}  // namespace

SweepHit PhysicsWorld::SweepSphereClosest(const SphereSweepQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Start) || !IsFiniteWorldPosition(Query.End) ||
        !std::isfinite(Query.Radius)) {
        return SweepHit{};
    }
    const JPH::SphereShape ProbeShape(std::clamp(Query.Radius, 0.01f, 1000.0f));
    return SweepShapeClosest(
        *Impl,
        ProbeShape,
        JPH::RMat44::sTranslation(ToJoltRVec3(Query.Start)),
        Query.Start,
        Query.End,
        Query.Filter
    );
}

std::vector<SweepHit> PhysicsWorld::SweepSphereAll(const SphereSweepQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Start) || !IsFiniteWorldPosition(Query.End) ||
        !std::isfinite(Query.Radius)) {
        return {};
    }
    const JPH::SphereShape ProbeShape(std::clamp(Query.Radius, 0.01f, 1000.0f));
    return SweepShapeAll(
        *Impl,
        ProbeShape,
        JPH::RMat44::sTranslation(ToJoltRVec3(Query.Start)),
        Query.Start,
        Query.End,
        Query.Filter
    );
}

SweepHit PhysicsWorld::SweepCapsuleClosest(const CapsuleSweepQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Start) || !IsFiniteWorldPosition(Query.End) ||
        !std::isfinite(Query.Radius) || !std::isfinite(Query.HalfHeight)) {
        return SweepHit{};
    }
    const JPH::CapsuleShape ProbeShape(
        std::clamp(Query.HalfHeight, 0.005f, 1000.0f),
        std::clamp(Query.Radius, 0.01f, 1000.0f)
    );
    const JPH::RMat44 StartTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(Query.Rotation), ToJoltRVec3(Query.Start));
    return SweepShapeClosest(*Impl, ProbeShape, StartTransform, Query.Start, Query.End, Query.Filter);
}

std::vector<SweepHit> PhysicsWorld::SweepCapsuleAll(const CapsuleSweepQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Start) || !IsFiniteWorldPosition(Query.End) ||
        !std::isfinite(Query.Radius) || !std::isfinite(Query.HalfHeight)) {
        return {};
    }
    const JPH::CapsuleShape ProbeShape(
        std::clamp(Query.HalfHeight, 0.005f, 1000.0f),
        std::clamp(Query.Radius, 0.01f, 1000.0f)
    );
    const JPH::RMat44 StartTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(Query.Rotation), ToJoltRVec3(Query.Start));
    return SweepShapeAll(*Impl, ProbeShape, StartTransform, Query.Start, Query.End, Query.Filter);
}

std::vector<OverlapHit> PhysicsWorld::OverlapSphere(const SphereOverlapQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Center) || !std::isfinite(Query.Radius)) {
        return {};
    }
    const JPH::SphereShape ProbeShape(std::clamp(Query.Radius, 0.01f, 1000.0f));
    return OverlapShapeAll(
        *Impl,
        ProbeShape,
        JPH::RMat44::sTranslation(ToJoltRVec3(Query.Center)),
        Query.Center,
        Query.Filter
    );
}

std::vector<OverlapHit> PhysicsWorld::OverlapBox(const BoxOverlapQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Center) || !IsFiniteVec3(Query.HalfExtents)) {
        return {};
    }
    const core::Vec3 SafeHalfExtents = glm::clamp(Query.HalfExtents, core::Vec3{0.005f}, core::Vec3{1000.0f});
    const f32 ConvexRadius = std::min({0.05f, SafeHalfExtents.x, SafeHalfExtents.y, SafeHalfExtents.z}) * 0.5f;
    const JPH::BoxShape ProbeShape(ToJoltVec3(SafeHalfExtents), ConvexRadius);
    const JPH::RMat44 ShapeTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(Query.Rotation), ToJoltRVec3(Query.Center));
    return OverlapShapeAll(*Impl, ProbeShape, ShapeTransform, Query.Center, Query.Filter);
}

std::vector<OverlapHit> PhysicsWorld::OverlapCapsule(const CapsuleOverlapQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Center) || !std::isfinite(Query.Radius) ||
        !std::isfinite(Query.HalfHeight)) {
        return {};
    }
    const JPH::CapsuleShape ProbeShape(
        std::clamp(Query.HalfHeight, 0.005f, 1000.0f),
        std::clamp(Query.Radius, 0.01f, 1000.0f)
    );
    const JPH::RMat44 ShapeTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(Query.Rotation), ToJoltRVec3(Query.Center));
    return OverlapShapeAll(*Impl, ProbeShape, ShapeTransform, Query.Center, Query.Filter);
}

}  // namespace plana::physics
