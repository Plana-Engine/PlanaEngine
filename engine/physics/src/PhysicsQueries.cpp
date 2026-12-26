// PhysicsWorld queries: navigation geometry, collision layers, raycasts, sweeps and overlaps.

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <tuple>

#include "PhysicsWorldInternal.h"
#include "plana/physics/PhysicsWorld.h"

namespace plana::physics {

bool IsNavigationGeometry(const TrackedBodyRecord& Record) noexcept {
    return Record.Owner == BodyOwnerKind::StandaloneCollider && !Record.IsSensor &&
        Record.MotionKind() == BodyMotionKind::Static;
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
        if (!IsNavigationGeometry(Record) || !IsBodyEntityAlive(Sim.Synced, Entity)) {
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

u32 PhysicsWorld::WallLayerMask() const noexcept {
    return Impl ? Impl->CompiledLayers.WallMask : 0u;
}

namespace {

constexpr f64 MaxRayLengthM = 1.0e6;

[[nodiscard]] std::optional<JPH::RRayCast> BuildRay(const RaycastQuery& Query) {
    const f32 DirectionLength = glm::length(Query.Direction);
    if (!std::isfinite(Query.MaxDistance) || Query.MaxDistance <= 0.0 || !IsFiniteWorldPosition(Query.Origin) ||
        !std::isfinite(DirectionLength) || DirectionLength <= 1e-6f) {
        return std::nullopt;
    }
    const auto LengthM = static_cast<f32>(std::min(Query.MaxDistance, MaxRayLengthM));
    return JPH::RRayCast(ToJoltRVec3(Query.Origin), ToJoltVec3(Query.Direction / DirectionLength * LengthM));
}

[[nodiscard]] RaycastHit BuildRaycastHit(
    const JoltSimulationState& Sim,
    const CompiledPhysicsLayers& Layers,
    const RaycastQuery& Query,
    const JPH::RRayCast& Ray,
    const JPH::RayCastResult& Result
) {
    const JPH::RVec3 Position = Ray.GetPointOnRay(Result.mFraction);
    RaycastHit Out{};
    Out.Hit = true;
    Out.Fraction = static_cast<f64>(Result.mFraction);
    Out.Distance = Out.Fraction * std::min(Query.MaxDistance, MaxRayLengthM);
    Out.Position = FromJoltRVec3(Position);

    const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Result.mBodyID);
    if (Lock.Succeeded()) {
        const JPH::Body& HitBody = Lock.GetBody();
        Out.Entity = world::EntityId::Unpack64(HitBody.GetUserData());
        Out.Normal = FromJoltVec3(HitBody.GetWorldSpaceSurfaceNormal(Result.mSubShapeID2, Position));
        Out.Surface = Sim.ResolveSubShapeSurface(HitBody, Result.mSubShapeID2);
        Out.Layer = Layers.NameFromObjectLayer(HitBody.GetObjectLayer());
        Out.IsSensor = HitBody.IsSensor();
    }
    return Out;
}

}  // namespace

RaycastHit PhysicsWorld::RaycastClosest(const RaycastQuery& Query) const {
    const std::optional<JPH::RRayCast> Ray = IsInitialized() ? BuildRay(Query) : std::nullopt;
    if (!Ray) {
        return RaycastHit{};
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const MaskedObjectLayerFilter LayerFilter(Query.Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Sim.Synced, Query.Filter);
    JPH::RayCastResult Result{};
    if (!Sim.JoltSystem.GetNarrowPhaseQuery()
             .CastRay(*Ray, Result, JPH::BroadPhaseLayerFilter{}, LayerFilter, BodyFilter)) {
        return RaycastHit{};
    }
    return BuildRaycastHit(Sim, Impl->CompiledLayers, Query, *Ray, Result);
}

std::vector<RaycastHit> PhysicsWorld::RaycastAll(const RaycastQuery& Query) const {
    const std::optional<JPH::RRayCast> Ray = IsInitialized() ? BuildRay(Query) : std::nullopt;
    if (!Ray) {
        return {};
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const MaskedObjectLayerFilter LayerFilter(Query.Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Sim.Synced, Query.Filter);
    JPH::RayCastSettings RaySettings{};
    RaySettings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> Collector;
    Sim.JoltSystem.GetNarrowPhaseQuery()
        .CastRay(*Ray, RaySettings, Collector, JPH::BroadPhaseLayerFilter{}, LayerFilter, BodyFilter);

    std::vector<RaycastHit> Hits;
    Hits.reserve(Collector.mHits.size());
    for (const JPH::RayCastResult& Result : Collector.mHits) {
        Hits.push_back(BuildRaycastHit(Sim, Impl->CompiledLayers, Query, *Ray, Result));
    }
    std::ranges::sort(Hits, [](const RaycastHit& Lhs, const RaycastHit& Rhs) {
        return std::tie(Lhs.Fraction, Lhs.Entity) < std::tie(Rhs.Fraction, Rhs.Entity);
    });
    return Hits;
}

namespace {

struct ShapeSweep {
    const JPH::Shape& Shape;
    JPH::Quat Rotation = JPH::Quat::sIdentity();
    core::WorldPosition64 Start;
    core::DVec3 Delta;
};

[[nodiscard]] core::DVec3 SweepDelta(const core::WorldPosition64& Start, const core::WorldPosition64& End) {
    return glm::clamp(End.OffsetFrom(Start), core::DVec3{-1.0e5}, core::DVec3{1.0e5});
}

void CastShape(
    const JoltSimulationState& Sim,
    const ShapeSweep& Sweep,
    const PhysicsQueryFilter& Filter,
    JPH::CastShapeCollector& Collector
) {
    const JPH::RVec3 Start = ToJoltRVec3(Sweep.Start);
    const JPH::RShapeCast Cast(
        &Sweep.Shape,
        JPH::Vec3::sReplicate(1.0f),
        JPH::RMat44::sRotationTranslation(Sweep.Rotation, Start),
        ToJoltVec3(core::Vec3{Sweep.Delta})
    );
    JPH::ShapeCastSettings CastSettings{};
    CastSettings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
    CastSettings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
    const MaskedObjectLayerFilter LayerFilter(Filter.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(Sim.Synced, Filter);
    Sim.JoltSystem.GetNarrowPhaseQuery()
        .CastShape(Cast, CastSettings, Start, Collector, JPH::BroadPhaseLayerFilter{}, LayerFilter, BodyFilter);
}

[[nodiscard]] SweepHit BuildSweepHit(
    const JoltSimulationState& Sim,
    const CompiledPhysicsLayers& Layers,
    const ShapeSweep& Sweep,
    const JPH::ShapeCastResult& Result
) {
    SweepHit Out{};
    Out.Hit = true;
    Out.Fraction = static_cast<f64>(Result.mFraction);
    Out.CentroidAtHit = Sweep.Start.Translated(Sweep.Delta * Out.Fraction);
    Out.ContactPoint = FromJoltRVec3(ToJoltRVec3(Sweep.Start) + JPH::RVec3(Result.mContactPointOn2));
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
    const ShapeSweep& Sweep,
    const PhysicsQueryFilter& Filter
) {
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> Collector;
    CastShape(*State.Sim, Sweep, Filter, Collector);
    return Collector.HadHit() ? BuildSweepHit(*State.Sim, State.CompiledLayers, Sweep, Collector.mHit) : SweepHit{};
}

[[nodiscard]] auto SortKey(const core::WorldPosition64& Position) {
    return std::tie(Position.X, Position.Y, Position.Z);
}

[[nodiscard]] std::vector<SweepHit> SweepShapeAll(
    const PhysicsWorld::ImplState& State,
    const ShapeSweep& Sweep,
    const PhysicsQueryFilter& Filter
) {
    JPH::AllHitCollisionCollector<JPH::CastShapeCollector> Collector;
    CastShape(*State.Sim, Sweep, Filter, Collector);

    std::vector<SweepHit> Contacts;
    Contacts.reserve(Collector.mHits.size());
    for (const JPH::ShapeCastResult& Result : Collector.mHits) {
        const SweepHit Contact = BuildSweepHit(*State.Sim, State.CompiledLayers, Sweep, Result);
        if (Contact.Entity.IsValid()) {
            Contacts.push_back(Contact);
        }
    }
    std::ranges::sort(Contacts, [](const SweepHit& Lhs, const SweepHit& Rhs) {
        return std::tuple(Lhs.Fraction, Lhs.Entity, SortKey(Lhs.ContactPoint)) <
            std::tuple(Rhs.Fraction, Rhs.Entity, SortKey(Rhs.ContactPoint));
    });

    std::vector<SweepHit> FirstPerEntity;
    for (const SweepHit& Contact : Contacts) {
        if (!std::ranges::contains(FirstPerEntity, Contact.Entity, &SweepHit::Entity)) {
            FirstPerEntity.push_back(Contact);
        }
    }
    return FirstPerEntity;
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
    const QueryBodyExclusionFilter BodyFilter(Sim.Synced, Filter);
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

    std::vector<OverlapHit> Hits;
    Hits.reserve(Collector.mHits.size());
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
        Hits.push_back(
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

    std::ranges::sort(Hits, [](const OverlapHit& Lhs, const OverlapHit& Rhs) {
        return std::tuple(Lhs.Entity, -Lhs.PenetrationDepthM, SortKey(Lhs.ContactPoint)) <
            std::tuple(Rhs.Entity, -Rhs.PenetrationDepthM, SortKey(Rhs.ContactPoint));
    });
    const auto Duplicates = std::ranges::unique(Hits, {}, &OverlapHit::Entity);
    Hits.erase(Duplicates.begin(), Duplicates.end());
    return Hits;
}

[[nodiscard]] JPH::SphereShape MakeSphereProbe(f32 Radius) {
    return JPH::SphereShape(std::clamp(Radius, 0.01f, 1000.0f));
}

[[nodiscard]] JPH::CapsuleShape MakeCapsuleProbe(f32 HalfHeight, f32 Radius) {
    return {std::clamp(HalfHeight, 0.005f, 1000.0f), std::clamp(Radius, 0.01f, 1000.0f)};
}

[[nodiscard]] bool IsUsable(const SphereSweepQuery& Query) {
    return IsFiniteWorldPosition(Query.Start) && IsFiniteWorldPosition(Query.End) && std::isfinite(Query.Radius);
}

[[nodiscard]] bool IsUsable(const CapsuleSweepQuery& Query) {
    return IsFiniteWorldPosition(Query.Start) && IsFiniteWorldPosition(Query.End) && std::isfinite(Query.Radius) &&
        std::isfinite(Query.HalfHeight);
}

}  // namespace

SweepHit PhysicsWorld::SweepSphereClosest(const SphereSweepQuery& Query) const {
    if (!IsInitialized() || !IsUsable(Query)) {
        return {};
    }
    const auto Probe = MakeSphereProbe(Query.Radius);
    return SweepShapeClosest(
        *Impl,
        ShapeSweep{
            .Shape = Probe,
            .Start = Query.Start,
            .Delta = SweepDelta(Query.Start, Query.End),
        },
        Query.Filter
    );
}

std::vector<SweepHit> PhysicsWorld::SweepSphereAll(const SphereSweepQuery& Query) const {
    if (!IsInitialized() || !IsUsable(Query)) {
        return {};
    }
    const auto Probe = MakeSphereProbe(Query.Radius);
    return SweepShapeAll(
        *Impl,
        ShapeSweep{
            .Shape = Probe,
            .Start = Query.Start,
            .Delta = SweepDelta(Query.Start, Query.End),
        },
        Query.Filter
    );
}

SweepHit PhysicsWorld::SweepCapsuleClosest(const CapsuleSweepQuery& Query) const {
    if (!IsInitialized() || !IsUsable(Query)) {
        return {};
    }
    const auto Probe = MakeCapsuleProbe(Query.HalfHeight, Query.Radius);
    return SweepShapeClosest(
        *Impl,
        ShapeSweep{
            .Shape = Probe,
            .Rotation = ToJoltQuat(Query.Rotation),
            .Start = Query.Start,
            .Delta = SweepDelta(Query.Start, Query.End),
        },
        Query.Filter
    );
}

std::vector<SweepHit> PhysicsWorld::SweepCapsuleAll(const CapsuleSweepQuery& Query) const {
    if (!IsInitialized() || !IsUsable(Query)) {
        return {};
    }
    const auto Probe = MakeCapsuleProbe(Query.HalfHeight, Query.Radius);
    return SweepShapeAll(
        *Impl,
        ShapeSweep{
            .Shape = Probe,
            .Rotation = ToJoltQuat(Query.Rotation),
            .Start = Query.Start,
            .Delta = SweepDelta(Query.Start, Query.End),
        },
        Query.Filter
    );
}

std::vector<OverlapHit> PhysicsWorld::OverlapSphere(const SphereOverlapQuery& Query) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Center) || !std::isfinite(Query.Radius)) {
        return {};
    }
    const JPH::SphereShape ProbeShape = MakeSphereProbe(Query.Radius);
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
    const JPH::CapsuleShape ProbeShape = MakeCapsuleProbe(Query.HalfHeight, Query.Radius);
    const JPH::RMat44 ShapeTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(Query.Rotation), ToJoltRVec3(Query.Center));
    return OverlapShapeAll(*Impl, ProbeShape, ShapeTransform, Query.Center, Query.Filter);
}

std::optional<core::WorldPosition64> PhysicsWorld::FindClosestPoint(
    world::EntityId Entity,
    const core::WorldPosition64& From
) const {
    if (!IsInitialized() || !IsFiniteWorldPosition(From)) {
        return std::nullopt;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const auto Record = Sim.BodiesByEntity.find(Entity);
    if (Record == Sim.BodiesByEntity.end()) {
        return std::nullopt;
    }
    const JPH::TransformedShape Shape = Sim.JoltSystem.GetBodyInterface().GetTransformedShape(Record->second.BodyId);
    const JPH::RVec3 Base = ToJoltRVec3(From);
    JPH::AABox Bounds = Shape.GetWorldSpaceBounds();
    Bounds.Translate(-Base);
    const JPH::Vec3 ToFarthestCorner = JPH::Vec3::sMax(Bounds.mMin.Abs(), Bounds.mMax.Abs());

    constexpr f32 ProbeRadiusM = 0.01f;
    const JPH::SphereShape Probe = MakeSphereProbe(ProbeRadiusM);
    JPH::CollideShapeSettings Settings;
    Settings.mMaxSeparationDistance = ToFarthestCorner.Length();
    Settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> Closest;
    Shape.CollideShape(
        &Probe,
        JPH::Vec3::sOne(),
        JPH::RMat44::sTranslation(Base),
        Settings,
        Base,
        Closest,
        JPH::ShapeFilter{}
    );
    if (!Closest.HadHit()) {
        return std::nullopt;
    }
    if (Closest.mHit.mPenetrationDepth >= ProbeRadiusM) {
        return From;
    }
    return From.Translated(core::DVec3{FromJoltVec3(Closest.mHit.mContactPointOn2)});
}

}  // namespace plana::physics
