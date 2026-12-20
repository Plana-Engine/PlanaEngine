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
    HashCombinePod(Hash, Collider.Layer.GetValue());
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

struct ColliderMeshGeometry {
    std::vector<core::Vec3> Positions;
    std::vector<u32> Indices;
};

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

void WarnColliderOnce(JoltSimulationState& Sim, std::string_view MeshPath, std::string_view Problem) {
    if (Sim.WarnedColliderMeshes.emplace(MeshPath).second) {
        PLANA_LOG_WARN("Collider mesh '{}' {}", MeshPath, Problem);
    }
}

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

CompiledPhysicsLayers CompiledPhysicsLayers::Compile(const PhysicsLayersTuningParams& Tuning) {
    CompiledPhysicsLayers Out{};
    constexpr std::array<core::StringId, 5> Builtins = {
        DefaultPhysicsLayer,
        CharacterPhysicsLayer,
        DebrisPhysicsLayer,
        RagdollPhysicsLayer,
        HitboxPhysicsLayer,
    };
    for (const core::StringId Name : Builtins) {
        const auto Index = static_cast<u8>(Out.Count++);
        Out.Names[Index] = Name;
        Out.IndexByName.emplace(Name, Index);
    }

    std::vector<core::StringId> CustomNames;
    for (const auto& [Name, _] : Tuning.Layers) {
        if (!Name.IsEmpty() && !Out.IndexByName.contains(Name)) {
            CustomNames.push_back(Name);
        }
    }
    std::ranges::sort(CustomNames, [](core::StringId Lhs, core::StringId Rhs) {
        return Lhs.GetText() < Rhs.GetText();
    });
    for (const core::StringId Name : CustomNames) {
        if (Out.Count >= MaxPhysicsLayers) {
            PLANA_LOG_ERROR(
                "physics_layers defines more than {} layers; ignoring '{}'",
                MaxPhysicsLayers,
                Name.GetText()
            );
            continue;
        }
        const auto Index = static_cast<u8>(Out.Count++);
        Out.Names[Index] = Name;
        Out.IndexByName.emplace(Name, Index);
    }

    for (const auto& [Name, LayerParams] : Tuning.Layers) {
        const std::optional<u8> IndexA = Out.FindIndex(Name);
        if (!IndexA.has_value()) {
            continue;
        }
        for (const core::StringId Partner : LayerParams.CollidesWith) {
            const std::optional<u8> IndexB = Out.FindIndex(Partner);
            if (!IndexB.has_value()) {
                PLANA_LOG_WARN(
                    "physics_layers: layer '{}' collides_with unknown layer '{}'",
                    Name.GetText(),
                    Partner.GetText()
                );
                continue;
            }
            Out.CollisionMasks[*IndexA] |= (1u << *IndexB);
            Out.CollisionMasks[*IndexB] |= (1u << *IndexA);
        }
    }

    for (usize Index = 0; Index < Out.Count; ++Index) {
        if (Index == CharacterIndex || Out.CollisionMasks[Index] != 0u) {
            Out.DefaultSensorDetectMask |= (1u << static_cast<u8>(Index));
        }
    }
    return Out;
}

u8 PhysicsWorld::ImplState::ResolveLayerIndex(core::StringId Layer) const {
    const core::StringId Effective = Layer.IsEmpty() ? DefaultPhysicsLayer : Layer;
    if (const std::optional<u8> Found = CompiledLayers.FindIndex(Effective); Found.has_value()) {
        return *Found;
    }
    bool ShouldWarn = false;
    {
        std::scoped_lock Lock(WarnedLayersMutex);
        ShouldWarn = WarnedUnknownLayers.insert(Effective).second;
    }
    if (ShouldWarn) {
        PLANA_LOG_WARN("Unknown physics layer '{}'; falling back to 'default'", Effective.GetText());
    }
    return CompiledPhysicsLayers::DefaultIndex;
}

u32 PhysicsWorld::ImplState::ResolveLayerBit(core::StringId Layer) const {
    const core::StringId Effective = Layer.IsEmpty() ? DefaultPhysicsLayer : Layer;
    if (const std::optional<u8> Found = CompiledLayers.FindIndex(Effective); Found.has_value()) {
        return 1u << *Found;
    }
    bool ShouldWarn = false;
    {
        std::scoped_lock Lock(WarnedLayersMutex);
        ShouldWarn = WarnedUnknownLayers.insert(Effective).second;
    }
    if (ShouldWarn) {
        PLANA_LOG_WARN("Unknown physics layer '{}' in query mask; ignoring it", Effective.GetText());
    }
    return 0u;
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
    TargetWorld.RegisterTuning<PhysicsLayersTuningParams>();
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
    auto NewSim = std::make_unique<JoltSimulationState>(&Impl->CompiledLayers);
    NewSim->Jobs = &InJobSystem;
    NewSim->Assets = InAssetManager;
    NewSim->AppliedSurfaceRevision = Impl->SurfacesRevision;
    NewSim->AppliedLayersRevision = Impl->LayersRevision;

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
        }
    }
    Sim.BodiesByEntity.clear();
    Sim.ContactCollector.ClearPending();
    Sim.LastContacts.clear();
}

namespace {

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
                *BodyRun = RigidBodyRuntimeComponent{.HasBody = true};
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

// Removes a standalone collider's tracked body from Jolt and forgets its record.
void DestroyStandaloneBody(PhysicsWorld::ImplState& State, world::EntityId Entity) {
    JoltSimulationState& Sim = *State.Sim;
    const auto Found = Sim.BodiesByEntity.find(Entity);
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    BodyInterface.RemoveBody(Found->second.BodyId);
    BodyInterface.DestroyBody(Found->second.BodyId);
    Sim.BodiesByEntity.erase(Found);
}

// Builds the Jolt body of a standalone collider that has no record and tracks it; a dynamic body starts at the given
// velocity. Returns whether a body was added.
[[nodiscard]] bool CreateStandaloneBody(
    PhysicsWorld::ImplState& State,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider,
    const RigidBodyComponent& RigidBody,
    const LockedAxesComponent& Locked,
    core::StringId Layer,
    u8 LayerIndex,
    bool IsSensor,
    f32 Friction,
    f32 Restitution,
    u64 ShapeHash,
    u64 SettingsHash,
    const core::Vec3& StartLinearVelocityMps,
    const core::Vec3& StartAngularVelocityRadPerSec
) {
    JoltSimulationState& Sim = *State.Sim;
    bool UsedMesh = true;
    JPH::RefConst<JPH::Shape> Shape = BuildJoltShape(Sim, Collider, Transform.Scale, RigidBody.MotionKind, &UsedMesh);
    const bool IsMoving = (RigidBody.MotionKind != BodyMotionKind::Static);

    JPH::BodyCreationSettings Settings(
        Shape,
        ToJoltRVec3(Transform.Position),
        ToJoltQuat(Transform.Rotation),
        ToJoltMotionType(RigidBody.MotionKind),
        EncodeObjectLayer(LayerIndex, IsMoving)
    );
    // Jolt finds the entity of a body through its user data (contacts, ray hits).
    Settings.mUserData = Entity.Pack64();
    Settings.mIsSensor = IsSensor;
    Settings.mFriction = Friction;
    Settings.mRestitution = Restitution;
    Settings.mLinearDamping = RigidBody.LinearDamping;
    Settings.mAngularDamping = RigidBody.AngularDamping;
    Settings.mGravityFactor = RigidBody.GravityFactor;
    Settings.mAllowSleeping = RigidBody.AllowSleeping;
    Settings.mMotionQuality =
        RigidBody.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
    Settings.mAllowedDOFs = BuildAllowedDofs(Locked);
    if (RigidBody.MotionKind == BodyMotionKind::Dynamic) {
        Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        Settings.mMassPropertiesOverride.mMass = RigidBody.MassKg;
        Settings.mLinearVelocity = ToJoltVec3(StartLinearVelocityMps);
        Settings.mAngularVelocity = ToJoltVec3(StartAngularVelocityRadPerSec);
    }

    const JPH::EActivation Activation =
        (RigidBody.MotionKind == BodyMotionKind::Static) ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
    const JPH::BodyID CreatedId = Sim.JoltSystem.GetBodyInterface().CreateAndAddBody(Settings, Activation);
    if (CreatedId.IsInvalid()) {
        return false;
    }
    Sim.BodiesByEntity.emplace(
        Entity,
        TrackedBodyRecord{
            .Entity = Entity,
            .BodyId = CreatedId,
            .MotionKind = RigidBody.MotionKind,
            .Layer = Layer,
            .LayerIndex = LayerIndex,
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
    return true;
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

namespace {

// Ragdolls that started during the last step: their runtime components say so from this tick on.
void ApplyStartedRagdolls(JoltSimulationState& Sim, PhysicsSourceWorld TargetWorld) {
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
}

void RefreshPhysicsLayers(PhysicsWorld::ImplState& State, PhysicsSourceWorld TargetWorld) {
    JoltSimulationState& Sim = *State.Sim;
    const u64 IncomingLayersRevision = TargetWorld.GetResourceRevision<PhysicsLayersTuningParams>();
    if (State.LayersRevision != IncomingLayersRevision || Sim.AppliedLayersRevision != IncomingLayersRevision) {
        State.LayerTuning = TargetWorld.GetResource<PhysicsLayersTuningParams>();
        State.CompiledLayers = CompiledPhysicsLayers::Compile(State.LayerTuning);
        State.LayersRevision = IncomingLayersRevision;
        Sim.AppliedLayersRevision = IncomingLayersRevision;
        std::scoped_lock Lock(State.WarnedLayersMutex);
        State.WarnedUnknownLayers.clear();
    }
}

// Removes the standalone bodies whose entity, collider or rigid body is gone or disabled.
void DestroyStaleStandaloneBodies(PhysicsWorld::ImplState& State, PhysicsSourceWorld TargetWorld) {
    JoltSimulationState& Sim = *State.Sim;
    std::vector<world::EntityId> Stale;
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (Record.Owner != BodyOwnerKind::StandaloneCollider) {
            continue;
        }
        const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
        const auto* Collider = TargetWorld.TryGet<ColliderComponent>(Entity);
        const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
        const bool RigidBodyActive = (RigidBody == nullptr) || RigidBody->Enabled;
        if (!TargetWorld.IsAlive(Entity) || Transform == nullptr || Collider == nullptr || !Collider->Enabled ||
            !RigidBodyActive) {
            Stale.push_back(Entity);
        }
    }
    for (const world::EntityId Entity : Stale) {
        DestroyStandaloneBody(State, Entity);
    }
}

// Pushes changed rigid body settings, friction and restitution to an existing body.
void UpdateBodySettings(
    JoltSimulationState& Sim,
    TrackedBodyRecord& Record,
    const ColliderComponent& Collider,
    const RigidBodyComponent& EffectiveRigidBody,
    const LockedAxesComponent& Locked,
    f32 Friction,
    f32 Restitution,
    u64 SettingsHash
) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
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

// Moves a static or kinematic body to its edited Transform; a kinematic body that stopped moving stops.
void FollowTransform(
    JPH::BodyInterface& BodyInterface,
    TrackedBodyRecord& Record,
    BodyMotionKind MotionKind,
    const world::TransformComponent& Transform,
    f32 FixedDeltaSec
) {
    if (MotionKind != BodyMotionKind::Dynamic &&
        TransformDiffers(Transform.Position, Transform.Rotation, Record.LastPosition, Record.LastRotation)) {
        if (MotionKind == BodyMotionKind::Kinematic && FixedDeltaSec > 1e-6f) {
            BodyInterface.MoveKinematic(
                Record.BodyId,
                ToJoltRVec3(Transform.Position),
                ToJoltQuat(Transform.Rotation),
                FixedDeltaSec
            );
            Record.KinematicMoving = true;
        } else {
            const JPH::EActivation Act =
                (MotionKind == BodyMotionKind::Static) ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
            BodyInterface.SetPositionAndRotation(
                Record.BodyId,
                ToJoltRVec3(Transform.Position),
                ToJoltQuat(Transform.Rotation),
                Act
            );
        }
        Record.LastPosition = Transform.Position;
        Record.LastRotation = SafeNormalizeQuat(Transform.Rotation);
    } else if (Record.KinematicMoving) {
        if (MotionKind == BodyMotionKind::Kinematic) {
            BodyInterface.SetLinearAndAngularVelocity(Record.BodyId, JPH::Vec3::sZero(), JPH::Vec3::sZero());
        }
        Record.KinematicMoving = false;
    }
}

// Creates, rebuilds or updates the body of one standalone collider. Returns whether a body was created.
bool SyncStandaloneCollider(
    PhysicsWorld::ImplState& State,
    PhysicsSourceWorld TargetWorld,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider,
    bool SurfaceTableChanged,
    f32 FixedDeltaSec
) {
    JoltSimulationState& Sim = *State.Sim;
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    if (!Collider.Enabled) {
        return false;
    }
    const auto* RigidBodyPtr = TargetWorld.TryGet<RigidBodyComponent>(Entity);
    if (RigidBodyPtr != nullptr && !RigidBodyPtr->Enabled) {
        return false;
    }

    const bool IsSensor = TargetWorld.TryGet<SensorComponent>(Entity) != nullptr;
    auto ExistingIt = Sim.BodiesByEntity.find(Entity);
    if (ExistingIt != Sim.BodiesByEntity.end() && ExistingIt->second.Owner != BodyOwnerKind::StandaloneCollider) {
        return false;
    }

    RigidBodyComponent EffectiveRigidBody{};
    if (RigidBodyPtr != nullptr) {
        EffectiveRigidBody = *RigidBodyPtr;
    } else {
        EffectiveRigidBody.MotionKind = BodyMotionKind::Static;
    }
    const core::StringId EffectiveLayer = Collider.Layer.IsEmpty() ? DefaultPhysicsLayer : Collider.Layer;
    const u8 EffectiveLayerIndex = State.ResolveLayerIndex(EffectiveLayer);

    const SurfaceMaterialParams& SurfParams = State.Surfaces.Get(Collider.Surface);
    const f32 Friction = (Collider.FrictionOverride >= 0.0f) ? Collider.FrictionOverride : SurfParams.Friction;
    const f32 Restitution =
        (Collider.RestitutionOverride >= 0.0f) ? Collider.RestitutionOverride : SurfParams.Restitution;

    const u64 ShapeHash = ComputeColliderShapeHash(Collider, Transform.Scale);
    LockedAxesComponent Locked{};
    if (const auto* LockedPtr = TargetWorld.TryGet<LockedAxesComponent>(Entity);
        LockedPtr != nullptr && RigidBodyPtr != nullptr) {
        Locked = *LockedPtr;
    }
    const u64 SettingsHash = ComputeBodySettingsHash(EffectiveRigidBody, Locked, Collider);

    if (ExistingIt != Sim.BodiesByEntity.end() &&
        (ExistingIt->second.MotionKind != EffectiveRigidBody.MotionKind || ExistingIt->second.IsSensor != IsSensor ||
         ExistingIt->second.Layer != EffectiveLayer || ExistingIt->second.LayerIndex != EffectiveLayerIndex)) {
        DestroyStandaloneBody(State, Entity);
        ExistingIt = Sim.BodiesByEntity.end();
    }
    if (ExistingIt == Sim.BodiesByEntity.end()) {
        auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity);
        const bool Resumes = BodyRun != nullptr && BodyRun->HasBody;
        const core::Vec3 StartLinearVelocityMps =
            Resumes ? BodyRun->LinearVelocityMps : EffectiveRigidBody.InitialLinearVelocityMps;
        const core::Vec3 StartAngularVelocityRadPerSec =
            Resumes ? BodyRun->AngularVelocityRadPerSec : EffectiveRigidBody.InitialAngularVelocityRadPerSec;
        if (BodyRun != nullptr) {
            BodyRun->HasBody = true;
        }
        return CreateStandaloneBody(
            State,
            Entity,
            Transform,
            Collider,
            EffectiveRigidBody,
            Locked,
            EffectiveLayer,
            EffectiveLayerIndex,
            IsSensor,
            Friction,
            Restitution,
            ShapeHash,
            SettingsHash,
            StartLinearVelocityMps,
            StartAngularVelocityRadPerSec
        );
    }

    TrackedBodyRecord& Record = ExistingIt->second;

    const bool ShapeChanged = (Record.ShapeHash != ShapeHash);
    if (ShapeChanged) {
        bool UsedMesh = true;
        JPH::RefConst<JPH::Shape> UpdatedShape =
            BuildJoltShape(Sim, Collider, Transform.Scale, EffectiveRigidBody.MotionKind, &UsedMesh);
        BodyInterface.SetShape(Record.BodyId, UpdatedShape, false, JPH::EActivation::Activate);
        Record.ShapeHash = UsedMesh ? ShapeHash : 0ULL;
        Record.LastScale = Transform.Scale;
        Record.Surface = Collider.Surface;
    }

    if (ShapeChanged || Record.SettingsHash != SettingsHash || SurfaceTableChanged) {
        UpdateBodySettings(Sim, Record, Collider, EffectiveRigidBody, Locked, Friction, Restitution, SettingsHash);
    }
    FollowTransform(BodyInterface, Record, EffectiveRigidBody.MotionKind, Transform, FixedDeltaSec);
    return false;
}

}  // namespace

void PhysicsWorld::SyncFromWorld(PhysicsSourceWorld TargetWorld, f32 FixedDeltaSec) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncFromWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    ApplyStartedRagdolls(Sim, TargetWorld);
    RefreshPhysicsLayers(*Impl, TargetWorld);
    SyncCharactersFromWorld(Sim, TargetWorld);
    SyncRagdollsFromWorld(*this, Sim, TargetWorld, FixedDeltaSec);

    Impl->Surfaces = TargetWorld.GetResource<SurfaceMaterialsTuningParams>();
    Impl->SurfacesRevision = TargetWorld.GetResourceRevision<SurfaceMaterialsTuningParams>();
    const bool SurfaceTableChanged = (Sim.AppliedSurfaceRevision != Impl->SurfacesRevision);

    DestroyStaleStandaloneBodies(*Impl, TargetWorld);
    bool AddedNewBodies = false;
    TargetWorld.Each<world::TransformComponent, ColliderComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Transform, const ColliderComponent& Collider) {
            if (SyncStandaloneCollider(
                    *Impl,
                    TargetWorld,
                    Entity,
                    Transform,
                    Collider,
                    SurfaceTableChanged,
                    FixedDeltaSec
                )) {
                AddedNewBodies = true;
            }
        }
    );

    if (AddedNewBodies && Sim.BodiesByEntity.size() >= 32u) {
        Sim.JoltSystem.OptimizeBroadPhase();
    }
    Sim.AppliedSurfaceRevision = Impl->SurfacesRevision;

    ApplyTeleportAndVelocityRequests(Sim, TargetWorld, !(FixedDeltaSec > 0.0f));
}

namespace {

// Jolt stays stable with collision steps of up to 1/60 s and asks for one collision step per started 1/60 s of a
// longer update (Jolt's HelloWorld sample), so ticks slower than 60 Hz split their update.
// The slack absorbs f32 rounding: an f32 1/60 s step times 60 is 1.00000005, still one collision step.
i32 JoltCollisionSteps(f32 StepSec) noexcept {
    constexpr f64 MaxStableCollisionStepHz = 60.0;
    constexpr f64 RoundingSlack = 1.0e-4;
    return std::max(
        1,
        static_cast<i32>(std::ceil((static_cast<f64>(StepSec) * MaxStableCollisionStepHz) - RoundingSlack))
    );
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
        "Jolt dropped contacts this step (update warning mask 0x{:X}); raise max_contacts or max_physics_bodies in "
        "plana_project.json",
        NewErrors
    );
}

[[nodiscard]] std::vector<world::EntityId> FindSensorOverlaps(
    JoltSimulationState& Sim,
    JPH::BodyID SensorBody,
    u32 DetectLayerMask
) {
    std::vector<world::EntityId> Inside;
    if (DetectLayerMask == 0u) {
        return Inside;
    }
    const JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterface();
    const JPH::RefConst<JPH::Shape> Shape = Bodies.GetShape(SensorBody);
    if (Shape == nullptr) {
        return Inside;
    }
    const JPH::RMat44 Transform = Bodies.GetCenterOfMassTransform(SensorBody);
    JPH::CollideShapeSettings Settings;
    Settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> Hits;
    const MovingOnlyBroadPhaseFilter BroadPhaseFilter;
    const MaskedObjectLayerFilter LayerFilter(DetectLayerMask);
    const PhysicsQueryFilter Filter{
        .LayerMask = DetectLayerMask,
        .MotionMask = KinematicBodyMotionMask | DynamicBodyMotionMask,
        .IgnoreSensors = true,
    };
    const QueryBodyExclusionFilter BodyFilter(Filter, SensorBody);
    Sim.JoltSystem.GetNarrowPhaseQuery().CollideShape(
        Shape,
        JPH::Vec3::sReplicate(1.0f),
        Transform,
        Settings,
        Transform.GetTranslation(),
        Hits,
        BroadPhaseFilter,
        LayerFilter,
        BodyFilter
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

void UpdateSensors(PhysicsWorld::ImplState& State, JoltSimulationState& Sim, PhysicsStepWorld& TargetWorld) {
    TargetWorld.Each<SensorComponent, SensorRuntimeComponent>(
        [&](world::EntityId Sensor, const SensorComponent& Marker, SensorRuntimeComponent& Runtime) {
            u32 DetectMask = State.CompiledLayers.DefaultSensorDetectMask;
            if (!Marker.DetectLayers.empty()) {
                DetectMask = 0u;
                for (const core::StringId LayerName : Marker.DetectLayers) {
                    DetectMask |= State.ResolveLayerBit(LayerName);
                }
            }
            const auto Body = Sim.BodiesByEntity.find(Sensor);
            const std::vector<world::EntityId> Now = (Body == Sim.BodiesByEntity.end() || !Body->second.IsSensor)
                ? std::vector<world::EntityId>{}
                : FindSensorOverlaps(Sim, Body->second.BodyId, DetectMask);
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

void PhysicsWorld::Step(PhysicsStepWorld TargetWorld, f32 FixedDeltaSec) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::Step");
    if (!IsInitialized() || FixedDeltaSec <= 0.0f) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    core::Timer StepTimer;
    Sim.ContactCollector.ClearPending();

    for (const BodyImpulseRequest& Impulse : TargetWorld.TakeRequests<BodyImpulseRequest>()) {
        AddImpulse(TargetWorld.Resolve(Impulse.Target), Impulse.ImpulseNs);
    }
    StepCharacters(*this, *Impl, Sim, TargetWorld, FixedDeltaSec);

    const JPH::EPhysicsUpdateError Error =
        Sim.JoltSystem
            .Update(FixedDeltaSec, JoltCollisionSteps(FixedDeltaSec), Sim.TempAllocator.get(), &Sim.JobAdapter);
    Sim.JobAdapter.WaitForDispatchedJobs();
    WarnNearCapacity(Sim, Impl->Config, Error);

    Sim.LastContacts = Sim.ContactCollector.DrainSortedEvents();
    for (CollisionMessage& Contact : Sim.LastContacts) {
        Contact.EntityA.Id = TargetWorld.GetUuid(Contact.EntityA.Entity);
        Contact.EntityB.Id = TargetWorld.GetUuid(Contact.EntityB.Entity);
        TargetWorld.WriteMessage(Contact);
    }
    UpdateSensors(*Impl, Sim, TargetWorld);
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

bool IsNavigationGeometry(const TrackedBodyRecord& Record) noexcept {
    return Record.Owner == BodyOwnerKind::StandaloneCollider && !Record.IsSensor &&
        Record.MotionKind == BodyMotionKind::Static;
}

std::vector<core::Vec3> PhysicsWorld::CollectNavigationTriangles() const {
    std::vector<core::Vec3> Triangles;
    if (!IsInitialized()) {
        return Triangles;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    constexpr i32 BatchTriangles = JPH::Shape::cGetTrianglesMinTrianglesRequested;
    std::array<JPH::Float3, static_cast<usize>(BatchTriangles) * 3> Batch{};
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (!IsNavigationGeometry(Record)) {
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
            {"layer", std::string(Record.Layer.GetText())},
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
