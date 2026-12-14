#include "plana/physics/PhysicsWorld.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

namespace {

std::mutex GlobalJoltInitializeMutex;
u32 GlobalJoltRefCount = 0;

void AcquireJoltGlobalTypes() {
    std::scoped_lock Lock(GlobalJoltInitializeMutex);
    if (GlobalJoltRefCount == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }
    ++GlobalJoltRefCount;
}

void ReleaseJoltGlobalTypes() noexcept {
    std::scoped_lock Lock(GlobalJoltInitializeMutex);
    if (GlobalJoltRefCount == 0) {
        return;
    }
    --GlobalJoltRefCount;
    if (GlobalJoltRefCount == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

void HashCombineBytes(u64& Seed, const void* Data, usize Size) noexcept {
    const auto* Bytes = static_cast<const u8*>(Data);
    for (usize Index = 0; Index < Size; ++Index) {
        Seed ^= static_cast<u64>(Bytes[Index]);
        Seed *= 1099511628211ULL;
    }
}

template <typename ValueType>
void HashCombinePod(u64& Seed, const ValueType& Value) noexcept {
    HashCombineBytes(Seed, &Value, sizeof(ValueType));
}

[[nodiscard]] u64 ComputeColliderShapeHash(const ColliderComponent& Collider, const core::Vec3& WorldScale) noexcept {
    u64 Hash = 14695981039346656037ULL;
    HashCombinePod(Hash, Collider.Shape);
    HashCombinePod(Hash, Collider.HalfExtents);
    HashCombinePod(Hash, Collider.Radius);
    HashCombinePod(Hash, Collider.HalfHeight);
    HashCombinePod(Hash, Collider.LocalOffset);
    HashCombinePod(Hash, Collider.LocalRotation);
    HashCombinePod(Hash, Collider.Surface);
    HashCombinePod(Hash, WorldScale);
    if (Collider.MeshAssetPath.IsSet()) {
        HashCombineBytes(Hash, Collider.MeshAssetPath.GetPath().data(), Collider.MeshAssetPath.GetPath().size());
    }
    return Hash;
}

[[nodiscard]] u64 ComputeBodySettingsHash(
    const RigidBodyComponent& Body,
    const LockedAxesComponent& Locked,
    const ColliderComponent& Collider
) noexcept {
    u64 Hash = 14695981039346656037ULL;
    HashCombinePod(Hash, Body.MotionKind);
    HashCombinePod(Hash, Body.Layer);
    HashCombinePod(Hash, Body.MassKg);
    HashCombinePod(Hash, Body.LinearDamping);
    HashCombinePod(Hash, Body.AngularDamping);
    HashCombinePod(Hash, Body.GravityFactor);
    HashCombinePod(Hash, Body.AllowSleeping);
    HashCombinePod(Hash, Body.ContinuousCollisionDetection);
    HashCombinePod(Hash, Locked.LockTranslationX);
    HashCombinePod(Hash, Locked.LockTranslationY);
    HashCombinePod(Hash, Locked.LockTranslationZ);
    HashCombinePod(Hash, Locked.LockRotationX);
    HashCombinePod(Hash, Locked.LockRotationY);
    HashCombinePod(Hash, Locked.LockRotationZ);
    HashCombinePod(Hash, Collider.Surface);
    HashCombinePod(Hash, Collider.FrictionOverride);
    HashCombinePod(Hash, Collider.RestitutionOverride);
    return Hash;
}

[[nodiscard]] JPH::EMotionType ToJoltMotionType(BodyMotionKind Kind) noexcept {
    switch (Kind) {
        case BodyMotionKind::Dynamic:
            return JPH::EMotionType::Dynamic;
        case BodyMotionKind::Kinematic:
            return JPH::EMotionType::Kinematic;
        case BodyMotionKind::Static:
            break;
    }
    return JPH::EMotionType::Static;
}

// Jolt accepts every combination, all six locked included (the body then neither moves nor turns).
[[nodiscard]] JPH::EAllowedDOFs BuildAllowedDofs(const LockedAxesComponent& Locked) noexcept {
    JPH::EAllowedDOFs Dofs = JPH::EAllowedDOFs::None;
    const auto AllowUnless = [&Dofs](bool IsLocked, JPH::EAllowedDOFs Axis) {
        if (!IsLocked) {
            Dofs = Dofs | Axis;
        }
    };
    AllowUnless(Locked.LockTranslationX, JPH::EAllowedDOFs::TranslationX);
    AllowUnless(Locked.LockTranslationY, JPH::EAllowedDOFs::TranslationY);
    AllowUnless(Locked.LockTranslationZ, JPH::EAllowedDOFs::TranslationZ);
    AllowUnless(Locked.LockRotationX, JPH::EAllowedDOFs::RotationX);
    AllowUnless(Locked.LockRotationY, JPH::EAllowedDOFs::RotationY);
    AllowUnless(Locked.LockRotationZ, JPH::EAllowedDOFs::RotationZ);
    return Dofs;
}

[[nodiscard]] bool TransformDiffers(
    const core::WorldPosition64& PositionA,
    const core::Quat& RotationA,
    const core::WorldPosition64& PositionB,
    const core::Quat& RotationB
) noexcept {
    if (PositionA.DistanceSquaredTo(PositionB) > 1e-10) {
        return true;
    }
    const core::Quat NormalizedA = SafeNormalizeQuat(RotationA);
    const core::Quat NormalizedB = SafeNormalizeQuat(RotationB);
    const f32 DotValue = std::abs(glm::dot(NormalizedA, NormalizedB));
    return DotValue < 0.999995f;
}

// Collision geometry of a ConvexHull / StaticTriangleMesh collider, unscaled.
struct ColliderMeshGeometry {
    std::vector<core::Vec3> Positions;
    std::vector<u32> Indices;
};

// Built-in primitive keys (asset/BuiltinPrimitives.h) need no asset manager; other paths load a cooked mesh.
[[nodiscard]] bool LoadColliderMeshGeometry(
    JoltSimulationState& Sim,
    const std::string& MeshAssetPath,
    ColliderMeshGeometry& OutGeometry
) {
    if (MeshAssetPath.empty()) {
        return false;
    }
    if (asset::IsBuiltinPrimitiveMeshPath(MeshAssetPath)) {
        asset::BuiltinPrimitiveMesh Primitive = asset::BuildBuiltinPrimitiveMesh(MeshAssetPath);
        OutGeometry.Positions.reserve(Primitive.Vertices.size());
        for (const asset::BuiltinPrimitiveVertex& Vertex : Primitive.Vertices) {
            OutGeometry.Positions.push_back(Vertex.Position);
        }
        OutGeometry.Indices = std::move(Primitive.Indices);
        return !OutGeometry.Positions.empty();
    }
    if (Sim.Assets == nullptr) {
        return false;
    }
    const asset::MeshLease Lease = Sim.Assets->LoadMeshSync(MeshAssetPath);
    const asset::MeshAssetPtr MeshData = Sim.Assets->GetMesh(Lease);
    bool Loaded = false;
    if (MeshData != nullptr && !MeshData->Vertices.empty()) {
        Loaded = true;
        OutGeometry.Positions.reserve(MeshData->Vertices.size());
        for (const asset::PbrStaticVertex& Vertex : MeshData->Vertices) {
            OutGeometry.Positions.emplace_back(Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]);
        }
        OutGeometry.Indices = MeshData->Indices;
    }
    return Loaded;
}

// Logs a collider mesh fallback once per mesh path.
void WarnColliderOnce(JoltSimulationState& Sim, std::string_view MeshPath, std::string_view Problem) {
    if (Sim.WarnedColliderMeshes.emplace(MeshPath).second) {
        PLANA_LOG_WARN(Physics, "Collider mesh '{}' {}", MeshPath, Problem);
    }
}

// Triangle mesh (static bodies) or convex hull of up to 256 sampled vertices for a mesh collider. Returns null,
// after logging why, when the collider falls back to a box of Collider.HalfExtents.
[[nodiscard]] JPH::RefConst<JPH::Shape> BuildMeshColliderShape(
    JoltSimulationState& Sim,
    const ColliderComponent& Collider,
    const core::Vec3& AbsoluteScale,
    BodyMotionKind MotionKind,
    const SurfacePhysicsMaterial* MaterialPtr,
    bool& OutMeshLoaded
) {
    ColliderMeshGeometry Geometry;
    OutMeshLoaded = LoadColliderMeshGeometry(Sim, Collider.MeshAssetPath.GetPath(), Geometry);
    if (!OutMeshLoaded) {
        WarnColliderOnce(Sim, Collider.MeshAssetPath.GetPath(), "could not be loaded; using a box collider");
        return {};
    }
    const bool WantsTriangleMesh = Collider.Shape == ColliderShapeKind::StaticTriangleMesh;
    if (WantsTriangleMesh && MotionKind != BodyMotionKind::Static) {
        WarnColliderOnce(
            Sim,
            Collider.MeshAssetPath.GetPath(),
            "is a StaticTriangleMesh on a moving body; using its convex hull"
        );
    }
    if (WantsTriangleMesh && MotionKind == BodyMotionKind::Static && Geometry.Indices.size() >= 3) {
        JPH::TriangleList Triangles;
        const usize TriangleCount = Geometry.Indices.size() / 3u;
        Triangles.reserve(TriangleCount);
        usize SkippedTriangles = 0;
        for (usize TriangleIndex = 0; TriangleIndex < TriangleCount; ++TriangleIndex) {
            const u32 Index0 = Geometry.Indices[TriangleIndex * 3u + 0u];
            const u32 Index1 = Geometry.Indices[TriangleIndex * 3u + 1u];
            const u32 Index2 = Geometry.Indices[TriangleIndex * 3u + 2u];
            if (Index0 >= Geometry.Positions.size() || Index1 >= Geometry.Positions.size() ||
                Index2 >= Geometry.Positions.size()) {
                ++SkippedTriangles;
                continue;
            }
            const core::Vec3 V0 = Geometry.Positions[Index0] * AbsoluteScale;
            const core::Vec3 V1 = Geometry.Positions[Index1] * AbsoluteScale;
            const core::Vec3 V2 = Geometry.Positions[Index2] * AbsoluteScale;
            Triangles.emplace_back(
                JPH::Float3(V0.x, V0.y, V0.z),
                JPH::Float3(V1.x, V1.y, V1.z),
                JPH::Float3(V2.x, V2.y, V2.z),
                0u
            );
        }
        if (SkippedTriangles > 0u) {
            WarnColliderOnce(
                Sim,
                Collider.MeshAssetPath.GetPath(),
                std::format("has {} triangles with out-of-range indices (skipped)", SkippedTriangles)
            );
        }
        JPH::PhysicsMaterialList MaterialList;
        MaterialList.push_back(MaterialPtr);
        JPH::MeshShapeSettings MeshSettings(Triangles, std::move(MaterialList));
        auto Result = MeshSettings.Create();
        if (!Result.IsValid()) {
            WarnColliderOnce(
                Sim,
                Collider.MeshAssetPath.GetPath(),
                std::format("failed as a triangle mesh ({}); using a box collider", Result.GetError().c_str())
            );
            return {};
        }
        return Result.Get();
    }

    JPH::Array<JPH::Vec3> HullPoints;
    constexpr usize MaxSamples = 256u;
    const usize VertexCount = Geometry.Positions.size();
    const usize Step = std::max<usize>(1u, (VertexCount + MaxSamples - 1u) / MaxSamples);
    HullPoints.reserve(std::min(VertexCount, MaxSamples));
    for (usize VertexIndex = 0; VertexIndex < VertexCount && HullPoints.size() < MaxSamples; VertexIndex += Step) {
        const core::Vec3 Position = Geometry.Positions[VertexIndex] * AbsoluteScale;
        HullPoints.emplace_back(Position.x, Position.y, Position.z);
    }
    JPH::ConvexHullShapeSettings HullSettings(HullPoints, 0.02f, MaterialPtr);
    auto Result = HullSettings.Create();
    if (!Result.IsValid()) {
        WarnColliderOnce(
            Sim,
            Collider.MeshAssetPath.GetPath(),
            std::format("failed as a convex hull ({}); using a box collider", Result.GetError().c_str())
        );
        return {};
    }
    return Result.Get();
}

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildJoltShape(
    JoltSimulationState& Sim,
    const ColliderComponent& Collider,
    const core::Vec3& RawScale,
    BodyMotionKind MotionKind,
    bool* OutUsedMeshAsset = nullptr
) {
    if (OutUsedMeshAsset != nullptr) {
        *OutUsedMeshAsset = true;
    }
    const core::Vec3 AbsoluteScale{
        std::max(0.001f, std::abs(RawScale.x)),
        std::max(0.001f, std::abs(RawScale.y)),
        std::max(0.001f, std::abs(RawScale.z)),
    };
    const f32 MaxScale = std::max({AbsoluteScale.x, AbsoluteScale.y, AbsoluteScale.z});
    const f32 MaxXzScale = std::max(AbsoluteScale.x, AbsoluteScale.z);
    const auto RawSurfIndex = static_cast<usize>(Collider.Surface);
    const usize SurfIndex =
        (RawSurfIndex < Sim.JoltMaterials.size()) ? RawSurfIndex : static_cast<usize>(SurfaceType::Default);
    const SurfacePhysicsMaterial* MaterialPtr = Sim.JoltMaterials[SurfIndex].GetPtr();

    JPH::RefConst<JPH::Shape> BaseShape;

    switch (Collider.Shape) {
        case ColliderShapeKind::Sphere: {
            const f32 Radius = std::max(0.01f, Collider.Radius * MaxScale);
            JPH::SphereShapeSettings Settings(Radius, MaterialPtr);
            auto Result = Settings.Create();
            if (Result.IsValid()) {
                BaseShape = Result.Get();
            }
            break;
        }
        case ColliderShapeKind::Capsule: {
            const f32 Radius = std::max(0.01f, Collider.Radius * MaxXzScale);
            const f32 HalfHeight = std::max(0.005f, Collider.HalfHeight * AbsoluteScale.y);
            JPH::CapsuleShapeSettings Settings(HalfHeight, Radius, MaterialPtr);
            auto Result = Settings.Create();
            if (Result.IsValid()) {
                BaseShape = Result.Get();
            }
            break;
        }
        case ColliderShapeKind::Cylinder: {
            const f32 Radius = std::max(0.01f, Collider.Radius * MaxXzScale);
            const f32 HalfHeight = std::max(0.01f, Collider.HalfHeight * AbsoluteScale.y);
            const f32 ConvexRadius = std::min(0.05f, std::min(Radius, HalfHeight) * 0.45f);
            JPH::CylinderShapeSettings Settings(HalfHeight, Radius, ConvexRadius, MaterialPtr);
            auto Result = Settings.Create();
            if (Result.IsValid()) {
                BaseShape = Result.Get();
            }
            break;
        }
        case ColliderShapeKind::ConvexHull:
        case ColliderShapeKind::StaticTriangleMesh: {
            bool MeshLoaded = false;
            BaseShape = BuildMeshColliderShape(Sim, Collider, AbsoluteScale, MotionKind, MaterialPtr, MeshLoaded);
            // A mesh that did not load is tried again on the next tick (it may not be cooked yet).
            if (!MeshLoaded && Collider.MeshAssetPath.IsSet() && OutUsedMeshAsset != nullptr) {
                *OutUsedMeshAsset = false;
            }
            break;
        }
        case ColliderShapeKind::Box:
            break;
    }

    if (BaseShape == nullptr) {
        const core::Vec3 ScaledHalf = glm::max(glm::abs(Collider.HalfExtents) * AbsoluteScale, core::Vec3{0.01f});
        const f32 MinAxis = std::min({ScaledHalf.x, ScaledHalf.y, ScaledHalf.z});
        const f32 ConvexRadius = std::min(0.05f, MinAxis * 0.45f);
        JPH::BoxShapeSettings BoxSettings(ToJoltVec3(ScaledHalf), ConvexRadius, MaterialPtr);
        auto Result = BoxSettings.Create();
        PLANA_VERIFY(Result.IsValid(), "Failed to create fallback Jolt BoxShape");
        BaseShape = Result.Get();
    }

    const bool HasOffset = glm::dot(Collider.LocalOffset, Collider.LocalOffset) > 1e-8f;
    const bool HasRotation = std::abs(glm::dot(Collider.LocalRotation, core::Quat{1.0f, 0.0f, 0.0f, 0.0f})) < 0.99999f;
    if (HasOffset || HasRotation) {
        const core::Vec3 ScaledOffset = Collider.LocalOffset * AbsoluteScale;
        JPH::RotatedTranslatedShapeSettings OffsetSettings(
            ToJoltVec3(ScaledOffset),
            ToJoltQuat(Collider.LocalRotation),
            BaseShape
        );
        auto OffsetResult = OffsetSettings.Create();
        if (OffsetResult.IsValid()) {
            return OffsetResult.Get();
        }
    }
    return BaseShape;
}

void DrawWireCircle(
    world::DebugDrawBuffer& OutDebug,
    const core::WorldPosition64& Center,
    const core::Vec3& AxisA,
    const core::Vec3& AxisB,
    f32 Radius,
    const core::Vec4& Color,
    u32 Segments = 16
) {
    constexpr f32 TwoPi = glm::two_pi<f32>();
    for (u32 Index = 0; Index < Segments; ++Index) {
        const f32 Angle0 = TwoPi * static_cast<f32>(Index) / static_cast<f32>(Segments);
        const f32 Angle1 = TwoPi * static_cast<f32>(Index + 1u) / static_cast<f32>(Segments);
        const core::Vec3 Offset0 = (AxisA * std::cos(Angle0) + AxisB * std::sin(Angle0)) * Radius;
        const core::Vec3 Offset1 = (AxisA * std::cos(Angle1) + AxisB * std::sin(Angle1)) * Radius;
        OutDebug.AddLine(Center.Translated(Offset0), Center.Translated(Offset1), Color, true, 1);
    }
}

}  // namespace

SurfaceType ExtractMaterialSurface(const JPH::PhysicsMaterial* Material) noexcept {
    if (Material == nullptr || Material == JPH::PhysicsMaterial::sDefault.GetPtr()) {
        return SurfaceType::Default;
    }
    // All custom materials registered by PhysicsWorld are SurfacePhysicsMaterial instances.
    const auto* Typed = static_cast<const SurfacePhysicsMaterial*>(Material);
    return Typed->Surface;
}

void WorldContactListener::ClearPending() {
    std::scoped_lock Lock(Mutex);
    Pending.clear();
}

std::vector<CollisionMessage> WorldContactListener::DrainSortedEvents() {
    std::vector<CollisionMessage> Drained;
    {
        std::scoped_lock Lock(Mutex);
        Drained.swap(Pending);
    }

    std::ranges::sort(Drained, [](const CollisionMessage& Lhs, const CollisionMessage& Rhs) {
        if (Lhs.EntityA.Entity != Rhs.EntityA.Entity) {
            return Lhs.EntityA.Entity < Rhs.EntityA.Entity;
        }
        if (Lhs.EntityB.Entity != Rhs.EntityB.Entity) {
            return Lhs.EntityB.Entity < Rhs.EntityB.Entity;
        }
        if (Lhs.NormalImpulseNs != Rhs.NormalImpulseNs) {
            return Lhs.NormalImpulseNs > Rhs.NormalImpulseNs;
        }
        if (Lhs.RelativeSpeedMps != Rhs.RelativeSpeedMps) {
            return Lhs.RelativeSpeedMps > Rhs.RelativeSpeedMps;
        }
        if (Lhs.SurfaceA != Rhs.SurfaceA) {
            return Lhs.SurfaceA < Rhs.SurfaceA;
        }
        if (Lhs.SurfaceB != Rhs.SurfaceB) {
            return Lhs.SurfaceB < Rhs.SurfaceB;
        }
        if (Lhs.ContactPoint.X != Rhs.ContactPoint.X) {
            return Lhs.ContactPoint.X < Rhs.ContactPoint.X;
        }
        if (Lhs.ContactPoint.Y != Rhs.ContactPoint.Y) {
            return Lhs.ContactPoint.Y < Rhs.ContactPoint.Y;
        }
        return Lhs.ContactPoint.Z < Rhs.ContactPoint.Z;
    });
    return Drained;
}

void WorldContactListener::OnContactAdded(
    const JPH::Body& Body1,
    const JPH::Body& Body2,
    const JPH::ContactManifold& Manifold,
    JPH::ContactSettings& /*Settings*/
) {
    // A sensor reports what is inside it after the step (UpdateSensors), not as contacts.
    if (Body1.IsSensor() || Body2.IsSensor()) {
        return;
    }

    world::EntityId EntityA = world::EntityId::Unpack64(Body1.GetUserData());
    world::EntityId EntityB = world::EntityId::Unpack64(Body2.GetUserData());
    if (!EntityA.IsValid() && !EntityB.IsValid()) {
        return;
    }

    JPH::RVec3 ContactPosition = Manifold.mBaseOffset;
    if (!Manifold.mRelativeContactPointsOn1.empty()) {
        ContactPosition = Manifold.GetWorldSpaceContactPointOn1(0);
    }

    core::Vec3 Normal = FromJoltVec3(Manifold.mWorldSpaceNormal);
    SurfaceType SurfA = ExtractMaterialSurface(Body1.GetShape()->GetMaterial(Manifold.mSubShapeID1));
    SurfaceType SurfB = ExtractMaterialSurface(Body2.GetShape()->GetMaterial(Manifold.mSubShapeID2));

    const JPH::Vec3 Velocity1 = Body1.GetPointVelocity(ContactPosition);
    const JPH::Vec3 Velocity2 = Body2.GetPointVelocity(ContactPosition);
    const core::Vec3 RelativeVelocity = FromJoltVec3(Velocity1 - Velocity2);
    const f32 ClosingSpeed = std::max(0.0f, glm::dot(RelativeVelocity, Normal));

    f32 InverseMassSum = 0.0f;
    if (Body1.IsDynamic()) {
        InverseMassSum += Body1.GetMotionProperties()->GetInverseMass();
    }
    if (Body2.IsDynamic()) {
        InverseMassSum += Body2.GetMotionProperties()->GetInverseMass();
    }
    const f32 EffectiveMass = (InverseMassSum > 1e-6f) ? (1.0f / InverseMassSum) : 0.0f;
    const f32 EstimatedImpulse = ClosingSpeed * EffectiveMass;

    if (EntityB < EntityA) {
        std::swap(EntityA, EntityB);
        std::swap(SurfA, SurfB);
        Normal = -Normal;
    }

    CollisionMessage Event{
        // The Uuids are filled where the step writes the messages (the listener runs on Jolt's threads).
        .EntityA = world::EntityRef{.Id = {}, .Entity = EntityA},
        .EntityB = world::EntityRef{.Id = {}, .Entity = EntityB},
        .ContactPoint = FromJoltRVec3(ContactPosition),
        .WorldNormal = Normal,
        .NormalImpulseNs = EstimatedImpulse,
        .RelativeSpeedMps = glm::length(RelativeVelocity),
        .SurfaceA = SurfA,
        .SurfaceB = SurfB,
    };

    std::scoped_lock Lock(Mutex);
    Pending.push_back(Event);
}

SurfaceType JoltSimulationState::ResolveSubShapeSurface(
    const JPH::Body& Body,
    const JPH::SubShapeID& SubShapeId
) const {
    const SurfaceType FromShape = ExtractMaterialSurface(Body.GetShape()->GetMaterial(SubShapeId));
    if (FromShape != SurfaceType::Default) {
        return FromShape;
    }
    const auto Found = BodiesByEntity.find(world::EntityId::Unpack64(Body.GetUserData()));
    if (Found != BodiesByEntity.end()) {
        return Found->second.Surface;
    }
    return SurfaceType::Default;
}

JPH::BodyID JoltSimulationState::FindBodyId(world::EntityId Entity) const noexcept {
    if (!Entity.IsValid()) {
        return JPH::BodyID{};
    }
    const auto Found = BodiesByEntity.find(Entity);
    if (Found == BodiesByEntity.end()) {
        return JPH::BodyID{};
    }
    return Found->second.BodyId;
}

PhysicsWorld::PhysicsWorld()
    : Impl(std::make_unique<ImplState>()) {}

PhysicsWorld::~PhysicsWorld() {
    Shutdown();
}

void PhysicsWorld::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<RigidBodyComponent>();
    TargetWorld.RegisterComponent<RigidBodyRuntimeComponent>();
    TargetWorld.RegisterComponent<LockedAxesComponent>();
    TargetWorld.RegisterComponent<ColliderComponent>();
    TargetWorld.RegisterComponent<CharacterControllerComponent>();
    TargetWorld.RegisterComponent<CharacterMoveInputComponent>();
    TargetWorld.RegisterComponent<CharacterExternalControlComponent>();
    TargetWorld.RegisterComponent<CharacterControllerRuntimeComponent>();
    TargetWorld.RegisterComponent<RagdollComponent>();
    TargetWorld.RegisterComponent<RagdollRuntimeComponent>();
    TargetWorld.RegisterTuning<SurfaceMaterialsTuningParams>();
    TargetWorld.RegisterRequest<CharacterJumpRequest>();
    TargetWorld.RegisterRequest<CharacterRootMotionRequest>();
    TargetWorld.RegisterRequest<CharacterAnimationTurnRequest>();
    TargetWorld.RegisterRequest<RagdollActivateRequest>();
    TargetWorld.RegisterRequest<RagdollRecoverRequest>();
    TargetWorld.RegisterRequest<BodyImpulseRequest>();
    TargetWorld.RegisterRequest<TeleportRequest>();
    TargetWorld.RegisterRequest<SetVelocityRequest>();
    TargetWorld.RegisterComponent<SensorComponent>();
    TargetWorld.RegisterComponent<SensorRuntimeComponent>();
    TargetWorld.RegisterMessage<CollisionMessage>();
    TargetWorld.RegisterMessage<SensorEnteredMessage>();
    TargetWorld.RegisterMessage<SensorExitedMessage>();
}

void PhysicsWorld::CreateSimulationState(core::JobSystem& InJobSystem, asset::AssetManager* InAssetManager) {
    auto NewSim = std::make_unique<JoltSimulationState>();
    NewSim->Jobs = &InJobSystem;
    NewSim->Assets = InAssetManager;
    NewSim->AppliedSurfaceRevision = Impl->SurfacesRevision;

    for (u8 SurfIndex = 0; SurfIndex < static_cast<u8>(SurfaceType::Count); ++SurfIndex) {
        NewSim->JoltMaterials[SurfIndex] = new SurfacePhysicsMaterial(static_cast<SurfaceType>(SurfIndex));
    }
    const JPH::EmptyShapeSettings EmptySettings;
    auto EmptyResult = EmptySettings.Create();
    PLANA_VERIFY(EmptyResult.IsValid(), "Failed to create Jolt EmptyShape");
    NewSim->EmptyCharacterShape = EmptyResult.Get();

    const u32 TemporaryBytes = std::max(Impl->Config.TemporaryAllocatorBytes, 2u * 1024u * 1024u);
    NewSim->TempAllocator = std::make_unique<JPH::TempAllocatorImpl>(TemporaryBytes);
    NewSim->JobAdapter.Initialize(InJobSystem);

    NewSim->JoltSystem.Init(
        Impl->Config.MaxBodies,
        0,
        Impl->Config.MaxBodies * 2u,
        Impl->Config.MaxContactConstraints,
        NewSim->BroadPhaseLayers,
        NewSim->ObjectVsBroadPhaseLayerFilterInstance,
        NewSim->ObjectPairFilter
    );

    JPH::PhysicsSettings Settings = NewSim->JoltSystem.GetPhysicsSettings();
    Settings.mNumVelocitySteps = std::max(2u, Impl->Config.VelocitySteps);
    Settings.mNumPositionSteps = std::max(1u, Impl->Config.PositionSteps);
    NewSim->JoltSystem.SetPhysicsSettings(Settings);
    NewSim->JoltSystem.SetGravity(ToJoltVec3(Impl->Config.Gravity));
    NewSim->JoltSystem.SetContactListener(&NewSim->ContactCollector);

    Impl->Sim = std::move(NewSim);
}

bool PhysicsWorld::Initialize(
    core::JobSystem& InJobSystem,
    asset::AssetManager* InAssetManager,
    const PhysicsWorldConfig& InConfig
) {
    if (Impl->Sim != nullptr) {
        return true;
    }

    AcquireJoltGlobalTypes();

    Impl->Config = InConfig;
    CreateSimulationState(InJobSystem, InAssetManager);
    PLANA_LOG_INFO(
        Physics,
        "Initialized Jolt PhysicsWorld (double_precision=true, deterministic={}, "
        "max_bodies={})",
        Impl->Config.Deterministic,
        Impl->Config.MaxBodies
    );
    return true;
}

void PhysicsWorld::Shutdown() {
    if (!Impl || !Impl->Sim) {
        return;
    }

    DestroyAllBodies();

    Impl->Sim->JobAdapter.Shutdown();
    Impl->Sim->TempAllocator.reset();
    Impl->Sim.reset();
    ReleaseJoltGlobalTypes();
}

bool PhysicsWorld::IsInitialized() const noexcept {
    return Impl && Impl->Sim != nullptr;
}

void PhysicsWorld::ResetSimulationState() {
    if (!IsInitialized()) {
        return;
    }
    DestroyAllBodies();

    // Jolt keeps freed body IDs, broad phase tree layout and counters after bodies are destroyed, so a scene
    // loaded after a reset would simulate differently from the same scene in a fresh world. Rebuilding the
    // Jolt system makes every scene load start from the same physics state (input replays depend on this).
    core::JobSystem* const Jobs = Impl->Sim->Jobs;
    asset::AssetManager* const Assets = Impl->Sim->Assets;
    Impl->Sim->JobAdapter.Shutdown();
    Impl->Sim.reset();
    CreateSimulationState(*Jobs, Assets);
}

void PhysicsWorld::DestroyAllBodies() {
    JoltSimulationState& Sim = *Impl->Sim;

    DestroyAllTrackedRagdolls(Sim);
    DestroyAllTrackedCharacters(Sim);

    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (Record.Owner == BodyOwnerKind::StandaloneCollider && !Record.BodyId.IsInvalid()) {
            BodyInterface.RemoveBody(Record.BodyId);
            BodyInterface.DestroyBody(Record.BodyId);
            Impl->NoteBodyChange(Record.MotionKind, Record.IsSensor);
        }
    }
    Sim.BodiesByEntity.clear();
    Sim.ContactCollector.ClearPending();
    Sim.LastContacts.clear();
}

namespace {

// TransformMovedByPhysics for a World or a system view that reads the components it checks.
template <typename SourceType>
bool IsMovedByPhysics(const SourceType& TargetWorld, world::EntityId Entity) {
    if (const auto* Character = TargetWorld.template TryGet<CharacterControllerComponent>(Entity)) {
        if (Character->Enabled && !TargetWorld.template Has<CharacterExternalControlComponent>(Entity)) {
            return true;
        }
    }
    if (const auto* RagdollRun = TargetWorld.template TryGet<RagdollRuntimeComponent>(Entity)) {
        if (RagdollRun->IsPhysicsActive()) {
            return true;
        }
    }
    const auto* RigidBody = TargetWorld.template TryGet<RigidBodyComponent>(Entity);
    const auto* Collider = TargetWorld.template TryGet<ColliderComponent>(Entity);
    return RigidBody != nullptr && RigidBody->Enabled && RigidBody->MotionKind == BodyMotionKind::Dynamic &&
        Collider != nullptr && Collider->Enabled;
}

// TeleportRequest and SetVelocityRequest, last one per entity, in entity order. A paused tick still places entities;
// a velocity waits for the next tick that moves.
void ApplyTeleportAndVelocityRequests(JoltSimulationState& Sim, PhysicsSourceWorld TargetWorld, bool Paused) {
    std::map<world::EntityId, TeleportRequest> Teleports;
    for (TeleportRequest& Request : TargetWorld.TakeRequests<TeleportRequest>()) {
        if (const world::EntityId Entity = TargetWorld.Resolve(Request.Target); Entity.IsValid()) {
            Teleports.insert_or_assign(Entity, Request);
        }
    }
    std::map<world::EntityId, SetVelocityRequest> Velocities;
    if (!Paused) {
        for (SetVelocityRequest& Request : TargetWorld.TakeRequests<SetVelocityRequest>()) {
            if (const world::EntityId Entity = TargetWorld.Resolve(Request.Target); Entity.IsValid()) {
                Velocities.insert_or_assign(Entity, Request);
            }
        }
    }
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    for (const auto& [Entity, Request] : Teleports) {
        const auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(Entity);
        if (!IsMovedByPhysics(TargetWorld, Entity) || (RagdollRun != nullptr && RagdollRun->IsPhysicsActive())) {
            PLANA_LOG_WARN(
                Physics,
                "TeleportRequest: entity {} is not a dynamic body or a character physics moves (an active ragdoll "
                "cannot be teleported); whoever moves it writes its Transform",
                Entity.Pack64()
            );
            continue;
        }
        const core::Quat Rotation = SafeNormalizeQuat(Request.Rotation);
        if (Sim.CharactersByEntity.contains(Entity)) {
            TeleportTrackedCharacter(Sim, Entity, Request.Position, Rotation);
        } else if (const auto Body = Sim.BodiesByEntity.find(Entity); Body != Sim.BodiesByEntity.end()) {
            BodyInterface.SetPositionAndRotation(
                Body->second.BodyId,
                ToJoltRVec3(Request.Position),
                ToJoltQuat(Rotation),
                JPH::EActivation::Activate
            );
            BodyInterface.SetLinearAndAngularVelocity(Body->second.BodyId, JPH::Vec3::sZero(), JPH::Vec3::sZero());
            Body->second.LastPosition = Request.Position;
            Body->second.LastRotation = Rotation;
            if (auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity)) {
                *BodyRun = RigidBodyRuntimeComponent{};
            }
        }
        if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
            Transform->Position = Request.Position;
            Transform->Rotation = Rotation;
            Transform->MarkTeleported();
        }
    }
    for (const auto& [Entity, Request] : Velocities) {
        const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
        const auto Body = Sim.BodiesByEntity.find(Entity);
        if (RigidBody == nullptr || RigidBody->MotionKind != BodyMotionKind::Dynamic ||
            Body == Sim.BodiesByEntity.end() || Body->second.Owner != BodyOwnerKind::StandaloneCollider) {
            PLANA_LOG_WARN(
                Physics,
                "SetVelocityRequest: entity {} has no dynamic rigid body (a kinematic body's velocity comes from how "
                "it "
                "moves; a character's from its CharacterController)",
                Entity.Pack64()
            );
            continue;
        }
        BodyInterface.SetLinearAndAngularVelocity(
            Body->second.BodyId,
            ToJoltVec3(Request.LinearVelocityMps),
            ToJoltVec3(Request.AngularVelocityRadPerSec)
        );
        BodyInterface.ActivateBody(Body->second.BodyId);
        if (auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity)) {
            BodyRun->LinearVelocityMps = Request.LinearVelocityMps;
            BodyRun->AngularVelocityRadPerSec = Request.AngularVelocityRadPerSec;
        }
    }
}

}  // namespace

bool TransformMovedByPhysics(const world::World& TargetWorld, world::EntityId Entity) {
    return IsMovedByPhysics(TargetWorld, Entity);
}

void FollowEditedTransform(world::World& TargetWorld, world::EntityId Entity) {
    if (!TransformMovedByPhysics(TargetWorld, Entity)) {
        return;
    }
    if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
        TargetWorld.SendRequest(
            TeleportRequest{
                .Target = TargetWorld.MakeRef(Entity),
                .Position = Transform->Position,
                .Rotation = Transform->Rotation,
            }
        );
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void PhysicsWorld::SyncFromWorld(PhysicsSourceWorld TargetWorld, f64 FixedDeltaSec) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncFromWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    // Ragdolls character.ragdoll_activation started this tick; their characters hand the body to them.
    for (const auto& [Entity, InheritedVelocity] : Sim.StartedRagdolls) {
        if (auto* RagdollRun = TargetWorld.RuntimeOf<RagdollRuntimeComponent>(Entity)) {
            RagdollRun->State = RagdollState::ActivePhysics;
            RagdollRun->ActiveTimerSec = 0.0f;
            RagdollRun->SettledTimerSec = 0.0f;
            RagdollRun->RecoveryTimerSec = 0.0f;
            RagdollRun->MaxLimbLinearSpeedMps = glm::length(InheritedVelocity);
        }
        if (auto* CharacterRun = TargetWorld.RuntimeOf<CharacterControllerRuntimeComponent>(Entity)) {
            CharacterRun->State = CharacterMovementState::Ragdoll;
            CharacterRun->StateTimerSec = 0.0f;
            CharacterRun->IsGrounded = false;
            CharacterRun->VelocityMps = InheritedVelocity;
        }
    }
    Sim.StartedRagdolls.clear();

    SyncCharactersFromWorld(Sim, TargetWorld);
    SyncRagdollsFromWorld(*this, Sim, TargetWorld, FixedDeltaSec);

    Impl->Surfaces = TargetWorld.GetResource<SurfaceMaterialsTuningParams>();
    Impl->SurfacesRevision = TargetWorld.GetResourceRevision<SurfaceMaterialsTuningParams>();
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const bool SurfaceTableChanged = (Sim.AppliedSurfaceRevision != Impl->SurfacesRevision);

    // Remove standalone bodies whose ColliderComponent was disabled/removed or entity died.
    std::vector<world::EntityId> Stale;
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (Record.Owner != BodyOwnerKind::StandaloneCollider) {
            continue;
        }
        const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
        const auto* Column = TargetWorld.TryGet<ColliderComponent>(Entity);
        const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
        const bool RigidBodyActive = (RigidBody == nullptr) || RigidBody->Enabled;
        if (!TargetWorld.IsAlive(Entity) || Transform == nullptr || Column == nullptr || !Column->Enabled ||
            !RigidBodyActive) {
            Stale.push_back(Entity);
        }
    }
    for (const world::EntityId Entity : Stale) {
        const auto Found = Sim.BodiesByEntity.find(Entity);
        if (Found != Sim.BodiesByEntity.end()) {
            if (Found->second.Owner == BodyOwnerKind::StandaloneCollider && !Found->second.BodyId.IsInvalid()) {
                BodyInterface.RemoveBody(Found->second.BodyId);
                BodyInterface.DestroyBody(Found->second.BodyId);
                Impl->NoteBodyChange(Found->second.MotionKind, Found->second.IsSensor);
            }
            Sim.BodiesByEntity.erase(Found);
        }
    }

    bool AddedNewBodies = false;

    // Deterministically iterate alive entities with Transform + Collider in ascending EntityId
    // order.
    TargetWorld.Each<world::TransformComponent, ColliderComponent>([&](world::EntityId Entity,
                                                                       const world::TransformComponent& Transform,
                                                                       const ColliderComponent& Collider) {
        if (!Collider.Enabled) {
            return;
        }
        const auto* RigidBodyPtr = TargetWorld.TryGet<RigidBodyComponent>(Entity);
        if (RigidBodyPtr != nullptr && !RigidBodyPtr->Enabled) {
            return;
        }

        const bool IsSensor = TargetWorld.TryGet<SensorComponent>(Entity) != nullptr;
        // Jolt finds the entity of a body through its user data (contacts, ray hits).
        const u64 EntityKey = Entity.Pack64();
        auto ExistingIt = Sim.BodiesByEntity.find(Entity);
        if (ExistingIt != Sim.BodiesByEntity.end() && ExistingIt->second.Owner != BodyOwnerKind::StandaloneCollider) {
            return;
        }

        RigidBodyComponent EffectiveRigidBody{};
        if (RigidBodyPtr != nullptr) {
            EffectiveRigidBody = *RigidBodyPtr;
        } else {
            EffectiveRigidBody.MotionKind = BodyMotionKind::Static;
            EffectiveRigidBody.Layer = IsSensor ? PhysicsLayer::TriggerSensor : PhysicsLayer::StaticWorld;
        }
        if (IsSensor) {
            EffectiveRigidBody.Layer = PhysicsLayer::TriggerSensor;
        } else if (EffectiveRigidBody.MotionKind == BodyMotionKind::Static && RigidBodyPtr == nullptr) {
            EffectiveRigidBody.Layer = PhysicsLayer::StaticWorld;
        }

        const SurfaceMaterialParams& SurfParams = Impl->Surfaces.Get(Collider.Surface);
        const f32 Friction = (Collider.FrictionOverride >= 0.0f) ? Collider.FrictionOverride : SurfParams.Friction;
        const f32 Restitution =
            (Collider.RestitutionOverride >= 0.0f) ? Collider.RestitutionOverride : SurfParams.Restitution;

        const u64 ShapeHash = ComputeColliderShapeHash(Collider, Transform.Scale);
        // Only a RigidBody's body takes LockedAxes; a collider alone is static anyway.
        LockedAxesComponent Locked{};
        if (const auto* LockedPtr = TargetWorld.TryGet<LockedAxesComponent>(Entity);
            LockedPtr != nullptr && RigidBodyPtr != nullptr) {
            Locked = *LockedPtr;
        }
        const u64 SettingsHash = ComputeBodySettingsHash(EffectiveRigidBody, Locked, Collider);

        if (ExistingIt == Sim.BodiesByEntity.end()) {
            bool UsedMesh = true;
            JPH::RefConst<JPH::Shape> Shape =
                BuildJoltShape(Sim, Collider, Transform.Scale, EffectiveRigidBody.MotionKind, &UsedMesh);

            JPH::BodyCreationSettings Settings(
                Shape,
                ToJoltRVec3(Transform.Position),
                ToJoltQuat(Transform.Rotation),
                ToJoltMotionType(EffectiveRigidBody.MotionKind),
                ToObjectLayer(EffectiveRigidBody.Layer)
            );
            Settings.mUserData = EntityKey;
            Settings.mIsSensor = IsSensor;
            Settings.mFriction = Friction;
            Settings.mRestitution = Restitution;
            Settings.mLinearDamping = EffectiveRigidBody.LinearDamping;
            Settings.mAngularDamping = EffectiveRigidBody.AngularDamping;
            Settings.mGravityFactor = EffectiveRigidBody.GravityFactor;
            Settings.mAllowSleeping = EffectiveRigidBody.AllowSleeping;
            Settings.mMotionQuality = EffectiveRigidBody.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast
                                                                                      : JPH::EMotionQuality::Discrete;
            Settings.mAllowedDOFs = BuildAllowedDofs(Locked);

            if (EffectiveRigidBody.MotionKind == BodyMotionKind::Dynamic) {
                Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                Settings.mMassPropertiesOverride.mMass = EffectiveRigidBody.MassKg;
                Settings.mLinearVelocity = ToJoltVec3(EffectiveRigidBody.InitialLinearVelocityMps);
                Settings.mAngularVelocity = ToJoltVec3(EffectiveRigidBody.InitialAngularVelocityRadPerSec);
            }

            const JPH::EActivation Activation = (EffectiveRigidBody.MotionKind == BodyMotionKind::Static)
                ? JPH::EActivation::DontActivate
                : JPH::EActivation::Activate;
            const JPH::BodyID CreatedId = BodyInterface.CreateAndAddBody(Settings, Activation);
            if (!CreatedId.IsInvalid()) {
                Sim.BodiesByEntity.emplace(
                    Entity,
                    TrackedBodyRecord{
                        .Entity = Entity,
                        .BodyId = CreatedId,
                        .MotionKind = EffectiveRigidBody.MotionKind,
                        .Layer = EffectiveRigidBody.Layer,
                        .Surface = Collider.Surface,
                        .FrictionOverride = Collider.FrictionOverride,
                        .RestitutionOverride = Collider.RestitutionOverride,
                        .IsSensor = IsSensor,
                        .Owner = BodyOwnerKind::StandaloneCollider,
                        .ShapeHash = UsedMesh ? ShapeHash : 0ULL,
                        .SettingsHash = SettingsHash,
                        .LastPosition = Transform.Position,
                        .LastRotation = SafeNormalizeQuat(Transform.Rotation),
                        .LastScale = Transform.Scale,
                    }
                );
                Impl->NoteBodyChange(EffectiveRigidBody.MotionKind, IsSensor);
                AddedNewBodies = true;
            }
            return;
        }

        TrackedBodyRecord& Record = ExistingIt->second;

        // Rebuild body cleanly if motion kind or sensor flag changed via live patching.
        if (Record.MotionKind != EffectiveRigidBody.MotionKind || Record.IsSensor != IsSensor ||
            Record.Layer != EffectiveRigidBody.Layer) {
            BodyInterface.RemoveBody(Record.BodyId);
            BodyInterface.DestroyBody(Record.BodyId);
            Impl->NoteBodyChange(Record.MotionKind, Record.IsSensor);
            Impl->NoteBodyChange(EffectiveRigidBody.MotionKind, IsSensor);
            Sim.BodiesByEntity.erase(ExistingIt);

            bool UsedMesh = true;
            JPH::RefConst<JPH::Shape> Shape =
                BuildJoltShape(Sim, Collider, Transform.Scale, EffectiveRigidBody.MotionKind, &UsedMesh);
            JPH::BodyCreationSettings Settings(
                Shape,
                ToJoltRVec3(Transform.Position),
                ToJoltQuat(Transform.Rotation),
                ToJoltMotionType(EffectiveRigidBody.MotionKind),
                ToObjectLayer(EffectiveRigidBody.Layer)
            );
            Settings.mUserData = EntityKey;
            Settings.mIsSensor = IsSensor;
            Settings.mFriction = Friction;
            Settings.mRestitution = Restitution;
            Settings.mLinearDamping = EffectiveRigidBody.LinearDamping;
            Settings.mAngularDamping = EffectiveRigidBody.AngularDamping;
            Settings.mGravityFactor = EffectiveRigidBody.GravityFactor;
            Settings.mAllowSleeping = EffectiveRigidBody.AllowSleeping;
            Settings.mMotionQuality = EffectiveRigidBody.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast
                                                                                      : JPH::EMotionQuality::Discrete;
            Settings.mAllowedDOFs = BuildAllowedDofs(Locked);
            if (EffectiveRigidBody.MotionKind == BodyMotionKind::Dynamic) {
                Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                Settings.mMassPropertiesOverride.mMass = EffectiveRigidBody.MassKg;
                // A rebuilt body keeps the velocity it had.
                if (const auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity)) {
                    Settings.mLinearVelocity = ToJoltVec3(BodyRun->LinearVelocityMps);
                    Settings.mAngularVelocity = ToJoltVec3(BodyRun->AngularVelocityRadPerSec);
                }
            }
            const JPH::BodyID RebuiltId = BodyInterface.CreateAndAddBody(
                Settings,
                (EffectiveRigidBody.MotionKind == BodyMotionKind::Static) ? JPH::EActivation::DontActivate
                                                                          : JPH::EActivation::Activate
            );
            if (!RebuiltId.IsInvalid()) {
                Sim.BodiesByEntity.emplace(
                    Entity,
                    TrackedBodyRecord{
                        .Entity = Entity,
                        .BodyId = RebuiltId,
                        .MotionKind = EffectiveRigidBody.MotionKind,
                        .Layer = EffectiveRigidBody.Layer,
                        .Surface = Collider.Surface,
                        .FrictionOverride = Collider.FrictionOverride,
                        .RestitutionOverride = Collider.RestitutionOverride,
                        .IsSensor = IsSensor,
                        .Owner = BodyOwnerKind::StandaloneCollider,
                        .ShapeHash = UsedMesh ? ShapeHash : 0ULL,
                        .SettingsHash = SettingsHash,
                        .LastPosition = Transform.Position,
                        .LastRotation = SafeNormalizeQuat(Transform.Rotation),
                        .LastScale = Transform.Scale,
                    }
                );
            }
            return;
        }

        const bool ShapeChanged = (Record.ShapeHash != ShapeHash);
        if (ShapeChanged) {
            bool UsedMesh = true;
            JPH::RefConst<JPH::Shape> UpdatedShape =
                BuildJoltShape(Sim, Collider, Transform.Scale, EffectiveRigidBody.MotionKind, &UsedMesh);
            BodyInterface.SetShape(Record.BodyId, UpdatedShape, false, JPH::EActivation::Activate);
            Impl->NoteBodyChange(Record.MotionKind, Record.IsSensor);
            Record.ShapeHash = UsedMesh ? ShapeHash : 0ULL;
            Record.LastScale = Transform.Scale;
            Record.Surface = Collider.Surface;
        }

        if (ShapeChanged || Record.SettingsHash != SettingsHash || SurfaceTableChanged) {
            BodyInterface.SetFriction(Record.BodyId, Friction);
            BodyInterface.SetRestitution(Record.BodyId, Restitution);
            BodyInterface.SetGravityFactor(Record.BodyId, EffectiveRigidBody.GravityFactor);
            BodyInterface.SetMotionQuality(
                Record.BodyId,
                EffectiveRigidBody.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast
                                                                : JPH::EMotionQuality::Discrete
            );
            if (EffectiveRigidBody.MotionKind == BodyMotionKind::Dynamic) {
                JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), Record.BodyId);
                if (Lock.Succeeded()) {
                    JPH::Body& JoltBody = Lock.GetBody();
                    JPH::MassProperties MassProps = JoltBody.GetShape()->GetMassProperties();
                    MassProps.ScaleToMass(EffectiveRigidBody.MassKg);
                    JoltBody.GetMotionProperties()->SetMassProperties(BuildAllowedDofs(Locked), MassProps);
                    JoltBody.GetMotionProperties()->SetLinearDamping(EffectiveRigidBody.LinearDamping);
                    JoltBody.GetMotionProperties()->SetAngularDamping(EffectiveRigidBody.AngularDamping);
                    JoltBody.SetAllowSleeping(EffectiveRigidBody.AllowSleeping);
                }
            }
            Record.SettingsHash = SettingsHash;
            Record.Surface = Collider.Surface;
            Record.FrictionOverride = Collider.FrictionOverride;
            Record.RestitutionOverride = Collider.RestitutionOverride;
        }

        // Physics owns a dynamic body's Transform (a TeleportRequest moves it); a static or kinematic body follows
        // the Transform its owner writes.
        if (EffectiveRigidBody.MotionKind != BodyMotionKind::Dynamic &&
            TransformDiffers(Transform.Position, Transform.Rotation, Record.LastPosition, Record.LastRotation)) {
            if (EffectiveRigidBody.MotionKind == BodyMotionKind::Kinematic && FixedDeltaSec > 1e-6) {
                BodyInterface.MoveKinematic(
                    Record.BodyId,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(Transform.Rotation),
                    static_cast<f32>(FixedDeltaSec)
                );
                Record.KinematicMoving = true;
            } else {
                const JPH::EActivation Act = (EffectiveRigidBody.MotionKind == BodyMotionKind::Static)
                    ? JPH::EActivation::DontActivate
                    : JPH::EActivation::Activate;
                BodyInterface.SetPositionAndRotation(
                    Record.BodyId,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(Transform.Rotation),
                    Act
                );
                Impl->NoteBodyChange(Record.MotionKind, Record.IsSensor);
            }
            Record.LastPosition = Transform.Position;
            Record.LastRotation = SafeNormalizeQuat(Transform.Rotation);
        } else if (Record.KinematicMoving) {
            // MoveKinematic sets the velocity that reaches the target in one tick; once the Transform stops, so must
            // the body, or it drifts past the Transform.
            if (EffectiveRigidBody.MotionKind == BodyMotionKind::Kinematic) {
                BodyInterface.SetLinearAndAngularVelocity(Record.BodyId, JPH::Vec3::sZero(), JPH::Vec3::sZero());
            }
            Record.KinematicMoving = false;
        }
    });

    if (AddedNewBodies && Sim.BodiesByEntity.size() >= 32u) {
        Sim.JoltSystem.OptimizeBroadPhase();
    }
    Sim.AppliedSurfaceRevision = Impl->SurfacesRevision;

    // After the bodies exist, so a body spawned earlier this tick can be teleported too.
    ApplyTeleportAndVelocityRequests(Sim, TargetWorld, !(FixedDeltaSec > 0.0));
}

namespace {

// Jolt stays stable with collision steps of up to 1/60 s and asks for one collision step per started 1/60 s of a
// longer update (Jolt's HelloWorld sample), so ticks slower than 60 Hz split their update.
i32 JoltCollisionSteps(f64 StepSec) noexcept {
    constexpr f64 MaxStableCollisionStepHz = 60.0;
    constexpr f64 RoundingSlack = 1.0e-9;
    return std::max(1, static_cast<i32>(std::ceil(StepSec * MaxStableCollisionStepHz - RoundingSlack)));
}

}  // namespace

namespace {

// Once per simulation state: the world holds 80% of the bodies its project allows, or Jolt dropped work because a
// cache filled up (the project's max_physics_bodies or max_contacts is too small for this scene).
void WarnNearCapacity(JoltSimulationState& Sim, const PhysicsWorldConfig& Config, JPH::EPhysicsUpdateError Error) {
    constexpr u32 WarnPercent = 80;
    if (!Sim.WarnedBodyCapacity && Sim.JoltSystem.GetNumBodies() * 100u >= Config.MaxBodies * WarnPercent) {
        Sim.WarnedBodyCapacity = true;
        PLANA_LOG_WARN(
            Physics,
            "{} of {} physics bodies in use; raise max_physics_bodies in plana_project.json before it runs out",
            Sim.JoltSystem.GetNumBodies(),
            Config.MaxBodies
        );
    }
    const u32 NewErrors = static_cast<u32>(Error) & ~Sim.WarnedUpdateErrors;
    if (NewErrors == 0u) {
        return;
    }
    Sim.WarnedUpdateErrors |= NewErrors;
    PLANA_LOG_WARN(
        Physics,
        "Jolt dropped contacts this step (update warning mask 0x{:X}); raise max_contacts or max_physics_bodies in "
        "plana_project.json",
        NewErrors
    );
}

// The entities of the bodies (characters included) that overlap the sensor body now, sorted, once each. The sensor's
// object layer decides what it can hold (ObjectLayerPairCollisionFilter: never static bodies or other sensors).
[[nodiscard]] std::vector<world::EntityId> FindSensorOverlaps(JoltSimulationState& Sim, JPH::BodyID SensorBody) {
    std::vector<world::EntityId> Inside;
    const JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterface();
    const JPH::RefConst<JPH::Shape> Shape = Bodies.GetShape(SensorBody);
    if (Shape == nullptr) {
        return Inside;
    }
    const JPH::RMat44 Transform = Bodies.GetCenterOfMassTransform(SensorBody);
    const JPH::ObjectLayer Layer = Bodies.GetObjectLayer(SensorBody);
    JPH::CollideShapeSettings Settings;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> Hits;
    Sim.JoltSystem.GetNarrowPhaseQuery().CollideShape(
        Shape,
        JPH::Vec3::sReplicate(1.0f),
        Transform,
        Settings,
        Transform.GetTranslation(),
        Hits,
        Sim.JoltSystem.GetDefaultBroadPhaseLayerFilter(Layer),
        Sim.JoltSystem.GetDefaultLayerFilter(Layer),
        JPH::IgnoreSingleBodyFilter(SensorBody)
    );
    for (const JPH::CollideShapeResult& Hit : Hits.mHits) {
        const world::EntityId Entity = world::EntityId::Unpack64(Bodies.GetUserData(Hit.mBodyID2));
        if (Entity.IsValid()) {
            Inside.push_back(Entity);
        }
    }
    std::ranges::sort(Inside);
    const auto Repeated = std::ranges::unique(Inside);
    Inside.erase(Repeated.begin(), Repeated.end());
    return Inside;
}

// Each sensor's SensorRuntimeComponent takes what is inside it after the step; what came in and what went out since
// the last step become SensorEnteredMessage / SensorExitedMessage, by sensor, then by entity.
void UpdateSensors(JoltSimulationState& Sim, PhysicsStepWorld& TargetWorld) {
    TargetWorld.Each<SensorComponent, SensorRuntimeComponent>(
        [&](world::EntityId Sensor, const SensorComponent& /*Marker*/, SensorRuntimeComponent& Runtime) {
            const auto Body = Sim.BodiesByEntity.find(Sensor);
            const std::vector<world::EntityId> Now = (Body == Sim.BodiesByEntity.end() || !Body->second.IsSensor)
                ? std::vector<world::EntityId>{}
                : FindSensorOverlaps(Sim, Body->second.BodyId);
            const world::EntityRef SensorRef = TargetWorld.MakeRef(Sensor);
            std::vector<world::EntityRef> Inside;
            Inside.reserve(Now.size());
            for (const world::EntityId Entity : Now) {
                Inside.push_back(TargetWorld.MakeRef(Entity));
            }
            for (const world::EntityRef& Before : Runtime.Inside) {
                if (!std::ranges::binary_search(Now, Before.Entity)) {
                    TargetWorld.WriteMessage(SensorExitedMessage{.Sensor = SensorRef, .Other = Before});
                }
            }
            for (const world::EntityRef& After : Inside) {
                const bool WasInside = std::ranges::any_of(Runtime.Inside, [&](const world::EntityRef& Before) {
                    return Before.Entity == After.Entity;
                });
                if (!WasInside) {
                    TargetWorld.WriteMessage(SensorEnteredMessage{.Sensor = SensorRef, .Other = After});
                }
            }
            Runtime.Inside = std::move(Inside);
        }
    );
}

}  // namespace

void PhysicsWorld::Step(PhysicsStepWorld TargetWorld, f64 FixedDeltaSec) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::Step");
    if (!IsInitialized() || FixedDeltaSec <= 0.0) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    core::Timer StepTimer;
    Sim.ContactCollector.ClearPending();

    for (const BodyImpulseRequest& Impulse : TargetWorld.TakeRequests<BodyImpulseRequest>()) {
        AddImpulse(TargetWorld.Resolve(Impulse.Target), Impulse.ImpulseNs);
    }
    StepCharacters(*this, *Impl, Sim, TargetWorld, FixedDeltaSec);

    const JPH::EPhysicsUpdateError Error = Sim.JoltSystem.Update(
        static_cast<f32>(FixedDeltaSec),
        JoltCollisionSteps(FixedDeltaSec),
        Sim.TempAllocator.get(),
        &Sim.JobAdapter
    );
    Sim.JobAdapter.WaitForDispatchedJobs();
    WarnNearCapacity(Sim, Impl->Config, Error);

    Sim.LastContacts = Sim.ContactCollector.DrainSortedEvents();
    for (CollisionMessage& Contact : Sim.LastContacts) {
        Contact.EntityA.Id = TargetWorld.GetUuid(Contact.EntityA.Entity);
        Contact.EntityB.Id = TargetWorld.GetUuid(Contact.EntityB.Entity);
        TargetWorld.WriteMessage(Contact);
    }
    UpdateSensors(Sim, TargetWorld);
    Sim.LastStepDurationMs = StepTimer.ElapsedMs();
    Sim.LastFixedDeltaSec = FixedDeltaSec;
    ++Sim.StepsExecuted;
}

void PhysicsWorld::SyncToWorld(PhysicsResultWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncToWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    SyncCharactersToWorld(Sim, TargetWorld);
    SyncRagdollsToWorld(*this, Sim, TargetWorld, Sim.LastFixedDeltaSec);

    const JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    std::vector<world::EntityId> SortedKeys;
    SortedKeys.reserve(Sim.BodiesByEntity.size());
    for (const auto& [Key, Record] : Sim.BodiesByEntity) {
        if (Record.Owner == BodyOwnerKind::StandaloneCollider && Record.MotionKind != BodyMotionKind::Static) {
            SortedKeys.push_back(Key);
        }
    }

    for (const world::EntityId Key : SortedKeys) {
        auto Found = Sim.BodiesByEntity.find(Key);
        if (Found == Sim.BodiesByEntity.end()) {
            continue;
        }
        TrackedBodyRecord& Record = Found->second;
        const world::EntityId Entity = Record.Entity;
        if (!TargetWorld.IsAlive(Entity)) {
            continue;
        }

        // Physics owns a dynamic body's Transform; a kinematic body's belongs to whoever moves it.
        if (Record.MotionKind == BodyMotionKind::Dynamic) {
            JPH::RVec3 JoltPosition{};
            JPH::Quat JoltRotation{};
            BodyInterface.GetPositionAndRotation(Record.BodyId, JoltPosition, JoltRotation);
            const core::WorldPosition64 NewPosition = FromJoltRVec3(JoltPosition);
            const core::Quat NewRotation = FromJoltQuat(JoltRotation);
            if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
                Transform->Position = NewPosition;
                Transform->Rotation = NewRotation;
            }
            Record.LastPosition = NewPosition;
            Record.LastRotation = NewRotation;
        }

        const core::Vec3 LinearVelocity = FromJoltVec3(BodyInterface.GetLinearVelocity(Record.BodyId));
        const core::Vec3 AngularVelocity = FromJoltVec3(BodyInterface.GetAngularVelocity(Record.BodyId));
        if (auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity)) {
            BodyRun->LinearVelocityMps = LinearVelocity;
            BodyRun->AngularVelocityRadPerSec = AngularVelocity;
        }
        Record.LastLinearVelocity = LinearVelocity;
        Record.LastAngularVelocity = AngularVelocity;
    }
}

u64 PhysicsWorld::GetStaticGeometryVersion() const noexcept {
    return Impl->StaticGeometryVersion;
}

std::vector<core::Vec3> PhysicsWorld::CollectStaticTriangles() const {
    std::vector<core::Vec3> Triangles;
    if (!IsInitialized()) {
        return Triangles;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    constexpr i32 BatchTriangles = JPH::Shape::cGetTrianglesMinTrianglesRequested;
    std::array<JPH::Float3, static_cast<usize>(BatchTriangles) * 3> Batch{};
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (Record.Owner != BodyOwnerKind::StandaloneCollider || Record.MotionKind != BodyMotionKind::Static ||
            Record.IsSensor) {
            continue;
        }
        const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Record.BodyId);
        if (!Lock.Succeeded()) {
            continue;
        }
        const JPH::Body& Body = Lock.GetBody();
        // Jolt gives triangles only for leaf shapes (a collider with a local offset is a RotatedTranslatedShape around
        // its box), in float positions: they come around the body's center of mass, and the double precision position
        // is added after.
        const JPH::TransformedShape Whole = Body.GetTransformedShape();
        JPH::AABox Bounds = Whole.GetWorldSpaceBounds();
        Bounds.ExpandBy(JPH::Vec3::sReplicate(0.01f));
        JPH::AllHitCollisionCollector<JPH::TransformedShapeCollector> Leaves;
        Whole.CollectTransformedShapes(Bounds, Leaves);
        const JPH::RVec3 Base = Body.GetCenterOfMassPosition();
        const core::WorldPosition64 Center = FromJoltRVec3(Base);
        for (const JPH::TransformedShape& Leaf : Leaves.mHits) {
            JPH::Shape::GetTrianglesContext Context{};
            Leaf.GetTrianglesStart(Context, Bounds, Base);
            while (true) {
                const i32 Count = Leaf.GetTrianglesNext(Context, BatchTriangles, Batch.data());
                if (Count == 0) {
                    break;
                }
                for (usize Vertex = 0; Vertex < static_cast<usize>(Count) * 3; ++Vertex) {
                    Triangles.emplace_back(
                        static_cast<f32>(Center.X + static_cast<f64>(Batch[Vertex].x)),
                        static_cast<f32>(Center.Y + static_cast<f64>(Batch[Vertex].y)),
                        static_cast<f32>(Center.Z + static_cast<f64>(Batch[Vertex].z))
                    );
                }
            }
        }
    }
    return Triangles;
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
    const MaskedObjectLayerFilter LayerFilter(Query.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(
        Sim.FindBodyId(Query.IgnoreEntity1),
        Sim.FindBodyId(Query.IgnoreEntity2),
        Query.IgnoreTriggers,
        &Sim.JoltSystem.GetBodyLockInterface(),
        Query.IgnoreEntity1.IsValid() ? Query.IgnoreEntity1.Pack64() : 0ULL,
        Query.IgnoreEntity2.IsValid() ? Query.IgnoreEntity2.Pack64() : 0ULL
    );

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
        Out.Layer = FromObjectLayer(HitBody.GetObjectLayer());
        Out.IsTrigger = HitBody.IsSensor();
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
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> Collector;

    const JoltSimulationState& Sim = *Impl->Sim;
    const MaskedObjectLayerFilter LayerFilter(Query.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(
        Sim.FindBodyId(Query.IgnoreEntity1),
        Sim.FindBodyId(Query.IgnoreEntity2),
        Query.IgnoreTriggers,
        &Sim.JoltSystem.GetBodyLockInterface(),
        Query.IgnoreEntity1.IsValid() ? Query.IgnoreEntity1.Pack64() : 0ULL,
        Query.IgnoreEntity2.IsValid() ? Query.IgnoreEntity2.Pack64() : 0ULL
    );

    Sim.JoltSystem.GetNarrowPhaseQuery()
        .CastRay(Ray, RaySettings, Collector, JPH::BroadPhaseLayerFilter{}, LayerFilter, BodyFilter);
    Collector.Sort();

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
            Item.Layer = FromObjectLayer(HitBody.GetObjectLayer());
            Item.IsTrigger = HitBody.IsSensor();
        }
        Hits.push_back(Item);
    }
    return Hits;
}

SweepHit PhysicsWorld::SweepSphereClosest(const SphereSweepQuery& Query) const {
    SweepHit Out{};
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Start) || !IsFiniteWorldPosition(Query.End) ||
        !std::isfinite(Query.Radius)) {
        return Out;
    }

    const JPH::SphereShape ProbeShape(std::clamp(Query.Radius, 0.01f, 1000.0f));
    const core::DVec3 RawDelta = Query.End.OffsetFrom(Query.Start);
    const core::DVec3 Delta = glm::clamp(RawDelta, core::DVec3{-1.0e5}, core::DVec3{1.0e5});
    const JPH::Vec3 SweepVector(static_cast<f32>(Delta.x), static_cast<f32>(Delta.y), static_cast<f32>(Delta.z));

    const JPH::RShapeCast Cast(
        &ProbeShape,
        JPH::Vec3::sReplicate(1.0f),
        JPH::RMat44::sTranslation(ToJoltRVec3(Query.Start)),
        SweepVector
    );
    JPH::ShapeCastSettings CastSettings{};
    CastSettings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
    CastSettings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> Collector;

    const JoltSimulationState& Sim = *Impl->Sim;
    const MaskedObjectLayerFilter LayerFilter(Query.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(
        Sim.FindBodyId(Query.IgnoreEntity1),
        Sim.FindBodyId(Query.IgnoreEntity2),
        Query.IgnoreTriggers,
        &Sim.JoltSystem.GetBodyLockInterface(),
        Query.IgnoreEntity1.IsValid() ? Query.IgnoreEntity1.Pack64() : 0ULL,
        Query.IgnoreEntity2.IsValid() ? Query.IgnoreEntity2.Pack64() : 0ULL
    );

    Sim.JoltSystem.GetNarrowPhaseQuery().CastShape(
        Cast,
        CastSettings,
        ToJoltRVec3(Query.Start),
        Collector,
        JPH::BroadPhaseLayerFilter{},
        LayerFilter,
        BodyFilter
    );

    if (!Collector.HadHit()) {
        return Out;
    }

    const JPH::ShapeCastResult& Result = Collector.mHit;
    Out.Hit = true;
    Out.Fraction = static_cast<f64>(Result.mFraction);
    Out.CentroidAtHit = Query.Start.Translated(Delta * Out.Fraction);
    Out.ContactPoint = FromJoltRVec3(ToJoltRVec3(Query.Start) + JPH::RVec3(Result.mContactPointOn2));
    Out.Normal = FromJoltVec3(-Result.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY()));

    const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Result.mBodyID2);
    if (Lock.Succeeded()) {
        const JPH::Body& HitBody = Lock.GetBody();
        Out.Entity = world::EntityId::Unpack64(HitBody.GetUserData());
        Out.Surface = Sim.ResolveSubShapeSurface(HitBody, Result.mSubShapeID2);
        Out.Layer = FromObjectLayer(HitBody.GetObjectLayer());
    }
    return Out;
}

SweepHit PhysicsWorld::SweepCapsuleClosest(const CapsuleSweepQuery& Query) const {
    SweepHit Out{};
    if (!IsInitialized() || !IsFiniteWorldPosition(Query.Start) || !IsFiniteWorldPosition(Query.End) ||
        !std::isfinite(Query.Radius) || !std::isfinite(Query.HalfHeight)) {
        return Out;
    }

    const JPH::CapsuleShape ProbeShape(
        std::clamp(Query.HalfHeight, 0.005f, 1000.0f),
        std::clamp(Query.Radius, 0.01f, 1000.0f)
    );
    const core::DVec3 RawDelta = Query.End.OffsetFrom(Query.Start);
    const core::DVec3 Delta = glm::clamp(RawDelta, core::DVec3{-1.0e5}, core::DVec3{1.0e5});
    const JPH::Vec3 SweepVector(static_cast<f32>(Delta.x), static_cast<f32>(Delta.y), static_cast<f32>(Delta.z));

    const JPH::RMat44 StartTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(Query.Rotation), ToJoltRVec3(Query.Start));
    const JPH::RShapeCast Cast(&ProbeShape, JPH::Vec3::sReplicate(1.0f), StartTransform, SweepVector);
    JPH::ShapeCastSettings CastSettings{};
    CastSettings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
    CastSettings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> Collector;

    const JoltSimulationState& Sim = *Impl->Sim;
    const MaskedObjectLayerFilter LayerFilter(Query.LayerMask);
    const QueryBodyExclusionFilter BodyFilter(
        Sim.FindBodyId(Query.IgnoreEntity1),
        Sim.FindBodyId(Query.IgnoreEntity2),
        Query.IgnoreTriggers,
        &Sim.JoltSystem.GetBodyLockInterface(),
        Query.IgnoreEntity1.IsValid() ? Query.IgnoreEntity1.Pack64() : 0ULL,
        Query.IgnoreEntity2.IsValid() ? Query.IgnoreEntity2.Pack64() : 0ULL
    );

    Sim.JoltSystem.GetNarrowPhaseQuery().CastShape(
        Cast,
        CastSettings,
        ToJoltRVec3(Query.Start),
        Collector,
        JPH::BroadPhaseLayerFilter{},
        LayerFilter,
        BodyFilter
    );

    if (!Collector.HadHit()) {
        return Out;
    }

    const JPH::ShapeCastResult& Result = Collector.mHit;
    Out.Hit = true;
    Out.Fraction = static_cast<f64>(Result.mFraction);
    Out.CentroidAtHit = Query.Start.Translated(Delta * Out.Fraction);
    Out.ContactPoint = FromJoltRVec3(ToJoltRVec3(Query.Start) + JPH::RVec3(Result.mContactPointOn2));
    Out.Normal = FromJoltVec3(-Result.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY()));

    const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), Result.mBodyID2);
    if (Lock.Succeeded()) {
        const JPH::Body& HitBody = Lock.GetBody();
        Out.Entity = world::EntityId::Unpack64(HitBody.GetUserData());
        Out.Surface = Sim.ResolveSubShapeSurface(HitBody, Result.mSubShapeID2);
        Out.Layer = FromObjectLayer(HitBody.GetObjectLayer());
    }
    return Out;
}

void PhysicsWorld::AddImpulse(world::EntityId Entity, const core::Vec3& ImpulseNs) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    if (const auto RagdollIt = Sim.RagdollsByEntity.find(Entity);
        RagdollIt != Sim.RagdollsByEntity.end() && RagdollIt->second->RagdollInstance != nullptr) {
        JPH::Ragdoll& JoltRagdoll = *RagdollIt->second->RagdollInstance;
        const usize LimbCount = std::max<usize>(1u, JoltRagdoll.GetBodyCount());
        JoltRagdoll.AddImpulse(ToJoltVec3(ImpulseNs / static_cast<f32>(LimbCount)));
        return;
    }
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        Sim.JoltSystem.GetBodyInterface().AddImpulse(BodyId, ToJoltVec3(ImpulseNs));
    }
}

void PhysicsWorld::SetLinearVelocity(world::EntityId Entity, const core::Vec3& LinearVelocityMps) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        Sim.JoltSystem.GetBodyInterface().SetLinearVelocity(BodyId, ToJoltVec3(LinearVelocityMps));
    }
}

core::Vec3 PhysicsWorld::GetLinearVelocity(world::EntityId Entity) const {
    if (!IsInitialized() || !Entity.IsValid()) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        return FromJoltVec3(Sim.JoltSystem.GetBodyInterface().GetLinearVelocity(BodyId));
    }
    return core::Vec3{0.0f, 0.0f, 0.0f};
}

core::Vec3 PhysicsWorld::GetAngularVelocity(world::EntityId Entity) const {
    if (!IsInitialized() || !Entity.IsValid()) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        return FromJoltVec3(Sim.JoltSystem.GetBodyInterface().GetAngularVelocity(BodyId));
    }
    return core::Vec3{0.0f, 0.0f, 0.0f};
}

bool PhysicsWorld::IsBodyActive(world::EntityId Entity) const {
    if (!IsInitialized() || !Entity.IsValid()) {
        return false;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        return Sim.JoltSystem.GetBodyInterface().IsActive(BodyId);
    }
    return false;
}

void PhysicsWorld::ActivateBody(world::EntityId Entity) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        Sim.JoltSystem.GetBodyInterface().ActivateBody(BodyId);
    }
}

usize PhysicsWorld::GetLastStepContactCount() const noexcept {
    if (!IsInitialized()) {
        return 0;
    }
    return Impl->Sim->LastContacts.size();
}

void PhysicsWorld::EmitDebugDraw(
    PhysicsDebugDrawWorld TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) const {
    if (!IsInitialized()) {
        return;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const f64 MaxDistanceSquared = Settings.MaxDistance * Settings.MaxDistance;

    if (Settings.DrawColliders || Settings.DrawVelocities) {
        std::vector<world::EntityId> Entities;
        TargetWorld.Each<ColliderComponent>([&](world::EntityId Entity, const ColliderComponent& /*Collider*/) {
            Entities.push_back(Entity);
        });
        std::ranges::sort(Entities);
        for (const world::EntityId Entity : Entities) {
            if (const auto BodyIt = Sim.BodiesByEntity.find(Entity);
                BodyIt != Sim.BodiesByEntity.end() && BodyIt->second.Owner != BodyOwnerKind::StandaloneCollider) {
                continue;
            }
            const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
            const auto* Collider = TargetWorld.TryGet<ColliderComponent>(Entity);
            if (Transform == nullptr || Collider == nullptr || !Collider->Enabled) {
                continue;
            }
            if (Transform->Position.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
                continue;
            }

            const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
            if (RigidBody != nullptr && !RigidBody->Enabled) {
                continue;
            }

            const core::Vec3 AbsoluteScale = glm::max(glm::abs(Transform->Scale), core::Vec3{0.001f});
            const core::WorldPosition64 ShapeCenter =
                Transform->Position.Translated(Transform->Rotation * (Collider->LocalOffset * AbsoluteScale));
            const core::Quat ShapeRotation = glm::normalize(Transform->Rotation * Collider->LocalRotation);

            if (Settings.DrawColliders) {
                core::Vec4 WireColor{0.25f, 0.90f, 0.45f, 1.0f};
                if (TargetWorld.TryGet<SensorComponent>(Entity) != nullptr) {
                    WireColor = core::Vec4{0.95f, 0.78f, 0.20f, 1.0f};
                } else if (RigidBody != nullptr && RigidBody->MotionKind == BodyMotionKind::Dynamic) {
                    WireColor = core::Vec4{0.20f, 0.80f, 1.0f, 1.0f};
                } else if (RigidBody != nullptr && RigidBody->MotionKind == BodyMotionKind::Kinematic) {
                    WireColor = core::Vec4{0.88f, 0.40f, 1.0f, 1.0f};
                }

                switch (Collider->Shape) {
                    case ColliderShapeKind::Sphere: {
                        const f32 MaxS = std::max({AbsoluteScale.x, AbsoluteScale.y, AbsoluteScale.z});
                        OutDebugDraw.AddWireSphere(ShapeCenter, Collider->Radius * MaxS, WireColor, 16, true, 1);
                        break;
                    }
                    case ColliderShapeKind::Capsule:
                    case ColliderShapeKind::Cylinder: {
                        const f32 Rad = Collider->Radius * std::max(AbsoluteScale.x, AbsoluteScale.z);
                        const f32 HalfH = Collider->HalfHeight * AbsoluteScale.y;
                        if (Collider->Shape == ColliderShapeKind::Capsule) {
                            OutDebugDraw.AddWireCapsule(ShapeCenter, Rad, HalfH, ShapeRotation, WireColor);
                            break;
                        }
                        const core::Vec3 UpAxis = ShapeRotation * core::Vec3{0.0f, 1.0f, 0.0f};
                        const core::Vec3 RightAxis = ShapeRotation * core::Vec3{1.0f, 0.0f, 0.0f};
                        const core::Vec3 ForwardAxis = ShapeRotation * core::Vec3{0.0f, 0.0f, 1.0f};
                        const core::WorldPosition64 Top = ShapeCenter.Translated(UpAxis * HalfH);
                        const core::WorldPosition64 Bot = ShapeCenter.Translated(-UpAxis * HalfH);
                        DrawWireCircle(OutDebugDraw, Top, RightAxis, ForwardAxis, Rad, WireColor, 14);
                        DrawWireCircle(OutDebugDraw, Bot, RightAxis, ForwardAxis, Rad, WireColor, 14);
                        OutDebugDraw
                            .AddLine(Top.Translated(RightAxis * Rad), Bot.Translated(RightAxis * Rad), WireColor);
                        OutDebugDraw
                            .AddLine(Top.Translated(-RightAxis * Rad), Bot.Translated(-RightAxis * Rad), WireColor);
                        OutDebugDraw
                            .AddLine(Top.Translated(ForwardAxis * Rad), Bot.Translated(ForwardAxis * Rad), WireColor);
                        OutDebugDraw
                            .AddLine(Top.Translated(-ForwardAxis * Rad), Bot.Translated(-ForwardAxis * Rad), WireColor);
                        break;
                    }
                    case ColliderShapeKind::Box:
                    case ColliderShapeKind::ConvexHull:
                    case ColliderShapeKind::StaticTriangleMesh: {
                        OutDebugDraw.AddWireBox(
                            ShapeCenter,
                            Collider->HalfExtents * AbsoluteScale,
                            ShapeRotation,
                            WireColor,
                            true,
                            1
                        );
                        break;
                    }
                }
            }

            const auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity);
            if (Settings.DrawVelocities && BodyRun != nullptr &&
                glm::dot(BodyRun->LinearVelocityMps, BodyRun->LinearVelocityMps) > 0.01f) {
                OutDebugDraw.AddLine(
                    ShapeCenter,
                    ShapeCenter.Translated(BodyRun->LinearVelocityMps * 0.25f),
                    core::Vec4{1.0f, 0.35f, 0.20f, 1.0f},
                    true,
                    1
                );
            }
        }
    }

    if (Settings.DrawContacts) {
        for (const CollisionMessage& Ev : Sim.LastContacts) {
            if (Ev.ContactPoint.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
                continue;
            }
            OutDebugDraw.AddWireSphere(Ev.ContactPoint, 0.06f, core::Vec4{1.0f, 0.15f, 0.15f, 1.0f}, 8, false, 1);
            OutDebugDraw.AddLine(
                Ev.ContactPoint,
                Ev.ContactPoint.Translated(Ev.WorldNormal * 0.35f),
                core::Vec4{1.0f, 0.90f, 0.15f, 1.0f},
                false,
                1
            );
        }
    }

    EmitCharacterDebugDraw(Sim, TargetWorld, OutDebugDraw, ViewOrigin, Settings);
    EmitRagdollDebugDraw(Sim, TargetWorld, OutDebugDraw, ViewOrigin, Settings);
}

u32 PhysicsWorld::GetActiveBodyCount() const noexcept {
    if (!IsInitialized()) {
        return 0;
    }
    return Impl->Sim->JoltSystem.GetNumActiveBodies(JPH::EBodyType::RigidBody);
}

u32 PhysicsWorld::GetTotalBodyCount() const noexcept {
    if (!IsInitialized()) {
        return 0;
    }
    return Impl->Sim->JoltSystem.GetNumBodies();
}

core::Json PhysicsWorld::Inspect() const {
    if (!IsInitialized()) {
        return core::Json{
            {"subsystem", "plana::physics::PhysicsWorld"},
            {"initialized", false},
        };
    }
    const JoltSimulationState& Sim = *Impl->Sim;

    return core::Json{
        {"subsystem", "plana::physics::PhysicsWorld"},
        {"initialized", true},
        {"double_precision", true},
        {"deterministic", Impl->Config.Deterministic},
        {"gravity", {Impl->Config.Gravity.x, Impl->Config.Gravity.y, Impl->Config.Gravity.z}},
        {"max_bodies", Impl->Config.MaxBodies},
        {"max_contacts", Impl->Config.MaxContactConstraints},
        {"steps_executed", Sim.StepsExecuted},
        {"last_step_ms", Sim.LastStepDurationMs},
        {"total_bodies", GetTotalBodyCount()},
        {"active_bodies", GetActiveBodyCount()},
        {"tracked_entities", Sim.BodiesByEntity.size()},
        {"tracked_characters", Sim.CharactersByEntity.size()},
        {"tracked_ragdolls", Sim.RagdollsByEntity.size()},
        {"characters", InspectCharacters(Sim)},
        {"ragdolls", InspectRagdolls(Sim)},
        {"last_step_contacts", Sim.LastContacts.size()},
        {"surface_revision", Impl->SurfacesRevision},
    };
}

core::Json PhysicsWorld::InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const {
    if (!IsInitialized() || !TargetWorld.IsAlive(Entity)) {
        return core::Json{
            {"subsystem", "plana::physics::PhysicsWorld"},
            {"alive", false},
        };
    }

    const JoltSimulationState& Sim = *Impl->Sim;
    const auto* EntityName = TargetWorld.TryGet<world::NameComponent>(Entity);
    core::Json Out{
        {"subsystem", "plana::physics::PhysicsWorld"},
        {"uuid", TargetWorld.GetUuid(Entity).ToString()},
        {"name", (EntityName != nullptr) ? EntityName->Name : std::string{}},
    };

    if (const auto BodyIt = Sim.BodiesByEntity.find(Entity); BodyIt != Sim.BodiesByEntity.end()) {
        const TrackedBodyRecord& Record = BodyIt->second;
        const bool Active = !Record.BodyId.IsInvalid() && Sim.JoltSystem.GetBodyInterface().IsActive(Record.BodyId);
        Out["rigid_body"] = {
            {"jolt_body_id", Record.BodyId.GetIndexAndSequenceNumber()},
            {"active", Active},
            {"surface", std::string(core::EnumName(Record.Surface))},
            {"linear_velocity",
             {Record.LastLinearVelocity.x, Record.LastLinearVelocity.y, Record.LastLinearVelocity.z}},
            {"angular_velocity",
             {Record.LastAngularVelocity.x, Record.LastAngularVelocity.y, Record.LastAngularVelocity.z}},
        };
    }

    if (const auto CharacterIt = Sim.CharactersByEntity.find(Entity);
        CharacterIt != Sim.CharactersByEntity.end() && CharacterIt->second != nullptr) {
        const TrackedCharacterRecord& CharacterRecord = *CharacterIt->second;
        Out["character"] = {
            {"state", core::EnumName(CharacterRecord.CachedState)},
            {"grounded", CharacterRecord.CachedGrounded},
            {"applied_crouch_shape", CharacterRecord.AppliedCrouchShape},
        };
    }

    if (const auto RagdollIt = Sim.RagdollsByEntity.find(Entity);
        RagdollIt != Sim.RagdollsByEntity.end() && RagdollIt->second != nullptr) {
        const TrackedRagdollRecord& RagdollRecord = *RagdollIt->second;
        core::Json LimbsArray = core::Json::MakeArray();
        for (const RagdollLimbPose& Limb : RagdollRecord.LimbPoses) {
            LimbsArray.PushBack({
                {"bone", asset::HumanoidBoneIdToVrmName(Limb.Bone)},
                {"joint_index", Limb.SkeletonJointIndex},
                {"world_position", {Limb.WorldPosition.X, Limb.WorldPosition.Y, Limb.WorldPosition.Z}},
                {"world_rotation",
                 {Limb.WorldRotation.w, Limb.WorldRotation.x, Limb.WorldRotation.y, Limb.WorldRotation.z}},
            });
        }
        Out["ragdoll"] = {
            {"active_physics", RagdollRecord.RagdollInstance != nullptr},
            {"group_id", RagdollRecord.GroupId},
            {"limbs", std::move(LimbsArray)},
        };
    } else if (TargetWorld.Has<RagdollComponent>(Entity)) {
        const auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(Entity);
        Out["ragdoll"] = {
            {"active_physics", false},
            {"state", core::EnumName(RagdollRun != nullptr ? RagdollRun->State : RagdollState::Inactive)},
            {"recovery_timer_sec", RagdollRun != nullptr ? RagdollRun->RecoveryTimerSec : 0.0f},
        };
    }

    return Out;
}

}  // namespace plana::physics
