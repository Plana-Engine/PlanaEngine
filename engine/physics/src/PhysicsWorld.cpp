#include "plana/physics/PhysicsWorld.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>

#include "PhysicsWorldInternal.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

namespace {

std::mutex GlobalJoltInitMutex;
u32 GlobalJoltRefCount = 0;

void AcquireJoltGlobalTypes() {
    std::scoped_lock Lock(GlobalJoltInitMutex);
    if (GlobalJoltRefCount == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }
    ++GlobalJoltRefCount;
}

void ReleaseJoltGlobalTypes() noexcept {
    std::scoped_lock Lock(GlobalJoltInitMutex);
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
    for (usize Idx = 0; Idx < Size; ++Idx) {
        Seed ^= static_cast<u64>(Bytes[Idx]);
        Seed *= 1099511628211ULL;
    }
}

template <typename ValueType>
void HashCombinePod(u64& Seed, const ValueType& Val) noexcept {
    HashCombineBytes(Seed, &Val, sizeof(ValueType));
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
    if (!Collider.MeshAssetPath.empty()) {
        HashCombineBytes(Hash, Collider.MeshAssetPath.data(), Collider.MeshAssetPath.size());
    }
    return Hash;
}

[[nodiscard]] u64 ComputeBodySettingsHash(const RigidBodyComponent& Body, const ColliderComponent& Collider) noexcept {
    u64 Hash = 14695981039346656037ULL;
    HashCombinePod(Hash, Body.MotionKind);
    HashCombinePod(Hash, Body.Layer);
    HashCombinePod(Hash, Body.MassKg);
    HashCombinePod(Hash, Body.LinearDamping);
    HashCombinePod(Hash, Body.AngularDamping);
    HashCombinePod(Hash, Body.GravityFactor);
    HashCombinePod(Hash, Body.AllowSleeping);
    HashCombinePod(Hash, Body.ContinuousCollisionDetection);
    HashCombinePod(Hash, Body.LockRotationX);
    HashCombinePod(Hash, Body.LockRotationY);
    HashCombinePod(Hash, Body.LockRotationZ);
    HashCombinePod(Hash, Collider.Surface);
    HashCombinePod(Hash, Collider.FrictionOverride);
    HashCombinePod(Hash, Collider.RestitutionOverride);
    HashCombinePod(Hash, Collider.IsTrigger);
    return Hash;
}

[[nodiscard]] JPH::EMotionType ToJoltMotionType(BodyMotionKind Kind) noexcept {
    switch (Kind) {
        case BodyMotionKind::Dynamic:
            return JPH::EMotionType::Dynamic;
        case BodyMotionKind::Kinematic:
            return JPH::EMotionType::Kinematic;
        case BodyMotionKind::Static:
        default:
            return JPH::EMotionType::Static;
    }
}

[[nodiscard]] JPH::EAllowedDOFs BuildAllowedDofs(const RigidBodyComponent& Body) noexcept {
    JPH::EAllowedDOFs Dofs =
        JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ;
    if (!Body.LockRotationX) {
        Dofs = Dofs | JPH::EAllowedDOFs::RotationX;
    }
    if (!Body.LockRotationY) {
        Dofs = Dofs | JPH::EAllowedDOFs::RotationY;
    }
    if (!Body.LockRotationZ) {
        Dofs = Dofs | JPH::EAllowedDOFs::RotationZ;
    }
    return Dofs;
}

[[nodiscard]] bool TransformDiffers(
    const core::WorldPos64& PosA,
    const core::Quat& RotA,
    const core::WorldPos64& PosB,
    const core::Quat& RotB
) noexcept {
    if (PosA.DistanceSquaredTo(PosB) > 1e-10) {
        return true;
    }
    const core::Quat NormalizedA = SafeNormalizeQuat(RotA);
    const core::Quat NormalizedB = SafeNormalizeQuat(RotB);
    const f32 DotVal = std::abs(glm::dot(NormalizedA, NormalizedB));
    return DotVal < 0.999995f;
}

[[nodiscard]] bool Vec3Differs(const core::Vec3& VecA, const core::Vec3& VecB) noexcept {
    const core::Vec3 Diff = VecA - VecB;
    return glm::dot(Diff, Diff) > 1e-8f;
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
    const asset::MeshAssetHandle Handle = Sim.Assets->LoadMeshSync(MeshAssetPath);
    const asset::MeshAssetPtr MeshData = Sim.Assets->GetMesh(Handle);
    bool Loaded = false;
    if (MeshData != nullptr && !MeshData->Vertices.empty()) {
        Loaded = true;
        OutGeometry.Positions.reserve(MeshData->Vertices.size());
        for (const asset::PbrStaticVertex& Vertex : MeshData->Vertices) {
            OutGeometry.Positions.emplace_back(Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]);
        }
        OutGeometry.Indices = MeshData->Indices;
    }
    if (Handle.IsValid()) {
        Sim.Assets->ReleaseMesh(Handle);
    }
    return Loaded;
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
    const core::Vec3 AbsScale{
        std::max(0.001f, std::abs(RawScale.x)),
        std::max(0.001f, std::abs(RawScale.y)),
        std::max(0.001f, std::abs(RawScale.z)),
    };
    const f32 MaxScale = std::max({AbsScale.x, AbsScale.y, AbsScale.z});
    const f32 MaxXzScale = std::max(AbsScale.x, AbsScale.z);
    const auto RawSurfIdx = static_cast<usize>(Collider.Surface);
    const usize SurfIdx =
        (RawSurfIdx < Sim.JoltMaterials.size()) ? RawSurfIdx : static_cast<usize>(SurfaceType::Default);
    const SurfacePhysicsMaterial* MaterialPtr = Sim.JoltMaterials[SurfIdx].GetPtr();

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
            const f32 HalfHeight = std::max(0.005f, Collider.HalfHeight * AbsScale.y);
            JPH::CapsuleShapeSettings Settings(HalfHeight, Radius, MaterialPtr);
            auto Result = Settings.Create();
            if (Result.IsValid()) {
                BaseShape = Result.Get();
            }
            break;
        }
        case ColliderShapeKind::Cylinder: {
            const f32 Radius = std::max(0.01f, Collider.Radius * MaxXzScale);
            const f32 HalfHeight = std::max(0.01f, Collider.HalfHeight * AbsScale.y);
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
            ColliderMeshGeometry Geometry;
            const bool LoadedValidMesh = LoadColliderMeshGeometry(Sim, Collider.MeshAssetPath, Geometry);
            if (LoadedValidMesh) {
                const bool UseTriMesh = (Collider.Shape == ColliderShapeKind::StaticTriangleMesh) &&
                    (MotionKind == BodyMotionKind::Static) && (Geometry.Indices.size() >= 3);
                if (UseTriMesh) {
                    JPH::TriangleList Triangles;
                    const usize TriCount = Geometry.Indices.size() / 3u;
                    Triangles.reserve(TriCount);
                    for (usize TriIdx = 0; TriIdx < TriCount; ++TriIdx) {
                        const u32 Idx0 = Geometry.Indices[TriIdx * 3u + 0u];
                        const u32 Idx1 = Geometry.Indices[TriIdx * 3u + 1u];
                        const u32 Idx2 = Geometry.Indices[TriIdx * 3u + 2u];
                        if (Idx0 >= Geometry.Positions.size() || Idx1 >= Geometry.Positions.size() ||
                            Idx2 >= Geometry.Positions.size()) {
                            continue;
                        }
                        const core::Vec3 V0 = Geometry.Positions[Idx0] * AbsScale;
                        const core::Vec3 V1 = Geometry.Positions[Idx1] * AbsScale;
                        const core::Vec3 V2 = Geometry.Positions[Idx2] * AbsScale;
                        Triangles.emplace_back(
                            JPH::Float3(V0.x, V0.y, V0.z),
                            JPH::Float3(V1.x, V1.y, V1.z),
                            JPH::Float3(V2.x, V2.y, V2.z),
                            0u
                        );
                    }
                    JPH::PhysicsMaterialList MaterialList;
                    MaterialList.push_back(MaterialPtr);
                    JPH::MeshShapeSettings MeshSettings(Triangles, std::move(MaterialList));
                    auto Result = MeshSettings.Create();
                    if (Result.IsValid()) {
                        BaseShape = Result.Get();
                    }
                } else {
                    JPH::Array<JPH::Vec3> HullPoints;
                    constexpr usize MaxSamples = 256u;
                    const usize VertCount = Geometry.Positions.size();
                    const usize Step = std::max<usize>(1u, (VertCount + MaxSamples - 1u) / MaxSamples);
                    HullPoints.reserve(std::min(VertCount, MaxSamples));
                    for (usize VertIdx = 0; VertIdx < VertCount && HullPoints.size() < MaxSamples; VertIdx += Step) {
                        const core::Vec3 Pos = Geometry.Positions[VertIdx] * AbsScale;
                        HullPoints.emplace_back(Pos.x, Pos.y, Pos.z);
                    }
                    JPH::ConvexHullShapeSettings HullSettings(HullPoints, 0.02f, MaterialPtr);
                    auto Result = HullSettings.Create();
                    if (Result.IsValid()) {
                        BaseShape = Result.Get();
                    }
                }
            }
            if (!LoadedValidMesh && !Collider.MeshAssetPath.empty() && OutUsedMeshAsset != nullptr) {
                *OutUsedMeshAsset = false;
            }
            break;
        }
        case ColliderShapeKind::Box:
        default:
            break;
    }

    if (BaseShape == nullptr) {
        const core::Vec3 ScaledHalf = glm::max(glm::abs(Collider.HalfExtents) * AbsScale, core::Vec3{0.01f});
        const f32 MinAxis = std::min({ScaledHalf.x, ScaledHalf.y, ScaledHalf.z});
        const f32 ConvexRadius = std::min(0.05f, MinAxis * 0.45f);
        JPH::BoxShapeSettings BoxSettings(ToJoltVec3(ScaledHalf), ConvexRadius, MaterialPtr);
        auto Result = BoxSettings.Create();
        PLANA_VERIFY(Result.IsValid(), "Failed to create fallback Jolt BoxShape");
        BaseShape = Result.Get();
    }

    const bool HasOffset = glm::dot(Collider.LocalOffset, Collider.LocalOffset) > 1e-8f;
    const bool HasRot = std::abs(glm::dot(Collider.LocalRotation, core::Quat{1.0f, 0.0f, 0.0f, 0.0f})) < 0.99999f;
    if (HasOffset || HasRot) {
        const core::Vec3 ScaledOffset = Collider.LocalOffset * AbsScale;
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
    const core::WorldPos64& Center,
    const core::Vec3& AxisA,
    const core::Vec3& AxisB,
    f32 Radius,
    const core::Vec4& Color,
    u32 Segments = 16
) {
    constexpr f32 TwoPi = glm::two_pi<f32>();
    for (u32 Idx = 0; Idx < Segments; ++Idx) {
        const f32 Angle0 = TwoPi * static_cast<f32>(Idx) / static_cast<f32>(Segments);
        const f32 Angle1 = TwoPi * static_cast<f32>(Idx + 1u) / static_cast<f32>(Segments);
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

std::vector<CollisionContactEvent> WorldContactListener::DrainSortedEvents() {
    std::vector<CollisionContactEvent> Drained;
    {
        std::scoped_lock Lock(Mutex);
        Drained.swap(Pending);
    }

    std::ranges::sort(Drained, [](const CollisionContactEvent& Lhs, const CollisionContactEvent& Rhs) {
        if (Lhs.EntityA != Rhs.EntityA) {
            return Lhs.EntityA < Rhs.EntityA;
        }
        if (Lhs.EntityB != Rhs.EntityB) {
            return Lhs.EntityB < Rhs.EntityB;
        }
        if (Lhs.IsTriggerOverlap != Rhs.IsTriggerOverlap) {
            return Lhs.IsTriggerOverlap < Rhs.IsTriggerOverlap;
        }
        if (Lhs.NormalImpulse != Rhs.NormalImpulse) {
            return Lhs.NormalImpulse > Rhs.NormalImpulse;
        }
        if (Lhs.RelativeSpeed != Rhs.RelativeSpeed) {
            return Lhs.RelativeSpeed > Rhs.RelativeSpeed;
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
    const bool IsSensor = Body1.IsSensor() || Body2.IsSensor();

    world::EntityId EntA = world::EntityId::Unpack64(Body1.GetUserData());
    world::EntityId EntB = world::EntityId::Unpack64(Body2.GetUserData());
    if (!EntA.IsValid() && !EntB.IsValid()) {
        return;
    }

    JPH::RVec3 ContactPos = Manifold.mBaseOffset;
    if (!Manifold.mRelativeContactPointsOn1.empty()) {
        ContactPos = Manifold.GetWorldSpaceContactPointOn1(0);
    }

    core::Vec3 Normal = FromJoltVec3(Manifold.mWorldSpaceNormal);
    SurfaceType SurfA = ExtractMaterialSurface(Body1.GetShape()->GetMaterial(Manifold.mSubShapeID1));
    SurfaceType SurfB = ExtractMaterialSurface(Body2.GetShape()->GetMaterial(Manifold.mSubShapeID2));

    const JPH::Vec3 Vel1 = Body1.GetPointVelocity(ContactPos);
    const JPH::Vec3 Vel2 = Body2.GetPointVelocity(ContactPos);
    const core::Vec3 RelVel = FromJoltVec3(Vel1 - Vel2);
    const f32 ClosingSpeed = std::max(0.0f, glm::dot(RelVel, Normal));

    f32 InvMassSum = 0.0f;
    if (Body1.IsDynamic()) {
        InvMassSum += Body1.GetMotionProperties()->GetInverseMass();
    }
    if (Body2.IsDynamic()) {
        InvMassSum += Body2.GetMotionProperties()->GetInverseMass();
    }
    const f32 EffectiveMass = (InvMassSum > 1e-6f) ? (1.0f / InvMassSum) : 0.0f;
    const f32 EstimatedImpulse = ClosingSpeed * EffectiveMass;

    if (EntB < EntA) {
        std::swap(EntA, EntB);
        std::swap(SurfA, SurfB);
        Normal = -Normal;
    }

    CollisionContactEvent Event{
        .EntityA = EntA,
        .EntityB = EntB,
        .ContactPoint = FromJoltRVec3(ContactPos),
        .WorldNormal = Normal,
        .NormalImpulse = EstimatedImpulse,
        .RelativeSpeed = glm::length(RelVel),
        .SurfaceA = SurfA,
        .SurfaceB = SurfB,
        .IsTriggerOverlap = IsSensor,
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
    const auto Found = BodiesByEntity.find(Body.GetUserData());
    if (Found != BodiesByEntity.end()) {
        return Found->second.Surface;
    }
    return SurfaceType::Default;
}

JPH::BodyID JoltSimulationState::FindBodyId(world::EntityId Entity) const noexcept {
    if (!Entity.IsValid()) {
        return JPH::BodyID{};
    }
    const auto Found = BodiesByEntity.find(Entity.Pack64());
    if (Found == BodiesByEntity.end()) {
        return JPH::BodyID{};
    }
    return Found->second.BodyId;
}

void JoltSimulationState::DestroyTrackedEntity(world::EntityId Entity, world::World* OptionalWorld) {
    if (!Entity.IsValid()) {
        return;
    }
    DestroyTrackedRagdoll(*this, Entity);
    DestroyTrackedCharacter(*this, Entity, OptionalWorld);
    DestroyTrackedVehicle(*this, Entity);
    const u64 Key = Entity.Pack64();
    const auto Found = BodiesByEntity.find(Key);
    if (Found != BodiesByEntity.end()) {
        if (Found->second.Owner == BodyOwnerKind::StandaloneCollider && !Found->second.BodyId.IsInvalid()) {
            JPH::BodyInterface& BodyIface = JoltSystem.GetBodyInterface();
            BodyIface.RemoveBody(Found->second.BodyId);
            BodyIface.DestroyBody(Found->second.BodyId);
        }
        BodiesByEntity.erase(Found);
    }
}

PhysicsWorld::PhysicsWorld()
    : Impl(std::make_unique<ImplState>()) {}

PhysicsWorld::~PhysicsWorld() {
    try {
        if (Impl) {
            Impl->WorldDestroyedSub.Reset();
        }
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][PhysicsWorld] Exception during destructor Shutdown\n", stderr);
    }
}

void PhysicsWorld::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<RigidBodyComponent>();
    TargetWorld.RegisterComponent<ColliderComponent>();
    TargetWorld.RegisterComponent<VehicleComponent>();
    TargetWorld.RegisterComponent<VehicleWheelVisualComponent>();
    TargetWorld.RegisterComponent<CharacterControllerComponent>();
    TargetWorld.RegisterComponent<RagdollComponent>();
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
    auto NewSim = std::make_unique<JoltSimulationState>();
    NewSim->Jobs = &InJobSystem;
    NewSim->Assets = InAssetManager;
    NewSim->AppliedSurfaceRevision = Impl->Surfaces.GetRevision();

    for (u8 SurfIdx = 0; SurfIdx < static_cast<u8>(SurfaceType::Count); ++SurfIdx) {
        NewSim->JoltMaterials[SurfIdx] = new SurfacePhysicsMaterial(static_cast<SurfaceType>(SurfIdx));
    }
    const JPH::EmptyShapeSettings EmptySettings;
    auto EmptyResult = EmptySettings.Create();
    PLANA_VERIFY(EmptyResult.IsValid(), "Failed to create Jolt EmptyShape");
    NewSim->EmptyCharacterShape = EmptyResult.Get();

    const u32 TempBytes = std::max(Impl->Config.TempAllocatorBytes, 2u * 1024u * 1024u);
    NewSim->TempAllocator = std::make_unique<JPH::TempAllocatorImpl>(TempBytes);
    NewSim->JobAdapter.Initialize(InJobSystem);

    NewSim->JoltSystem.Init(
        Impl->Config.MaxBodies,
        0,
        Impl->Config.MaxBodyPairs,
        Impl->Config.MaxContactConstraints,
        NewSim->BpLayers,
        NewSim->ObjVsBpFilter,
        NewSim->ObjPairFilter
    );

    JPH::PhysicsSettings Settings = NewSim->JoltSystem.GetPhysicsSettings();
    Settings.mNumVelocitySteps = std::max(2u, Impl->Config.VelocitySteps);
    Settings.mNumPositionSteps = std::max(1u, Impl->Config.PositionSteps);
    NewSim->JoltSystem.SetPhysicsSettings(Settings);
    NewSim->JoltSystem.SetGravity(ToJoltVec3(Impl->Config.Gravity));
    NewSim->JoltSystem.SetContactListener(&NewSim->ContactCollector);

    Impl->Sim = std::move(NewSim);
    PLANA_LOG_INFO(
        "Physics",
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

    ResetSimulationState();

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
    JoltSimulationState& Sim = *Impl->Sim;

    DestroyAllTrackedRagdolls(Sim);
    DestroyAllTrackedCharacters(Sim);
    DestroyAllTrackedVehicles(Sim);

    JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.BodiesByEntity.size());
    for (const auto& [Key, Record] : Sim.BodiesByEntity) {
        if (Record.Owner == BodyOwnerKind::StandaloneCollider) {
            SortedKeys.push_back(Key);
        }
    }
    std::ranges::sort(SortedKeys);
    for (const u64 Key : SortedKeys) {
        const auto Found = Sim.BodiesByEntity.find(Key);
        if (Found != Sim.BodiesByEntity.end() && !Found->second.BodyId.IsInvalid()) {
            BodyIface.RemoveBody(Found->second.BodyId);
            BodyIface.DestroyBody(Found->second.BodyId);
        }
    }
    Sim.BodiesByEntity.clear();
    Sim.ContactCollector.ClearPending();
    Sim.LastContacts.clear();
}

void PhysicsWorld::BindWorldLifecycle(world::World& TargetWorld) {
    if (!Impl) {
        return;
    }
    Impl->WorldDestroyedSub = TargetWorld.SubscribeEntityDestroyed(
        [this](world::World& SourceWorld, world::EntityId DestroyedEntity, const core::Uuid& /*Id*/) {
            if (Impl && Impl->Sim) {
                Impl->Sim->DestroyTrackedEntity(DestroyedEntity, &SourceWorld);
            }
        }
    );
}

void PhysicsWorld::SetGravity(const core::Vec3& Gravity) {
    Impl->Config.Gravity = Gravity;
    if (IsInitialized()) {
        Impl->Sim->JoltSystem.SetGravity(ToJoltVec3(Gravity));
    }
}

core::Vec3 PhysicsWorld::GetGravity() const noexcept {
    return Impl ? Impl->Config.Gravity : core::Vec3{0.0f, -9.81f, 0.0f};
}

SurfaceMaterialTable& PhysicsWorld::GetSurfaces() noexcept {
    return Impl->Surfaces;
}

const SurfaceMaterialTable& PhysicsWorld::GetSurfaces() const noexcept {
    return Impl->Surfaces;
}

VehicleTuningStore& PhysicsWorld::GetVehicleTuning() noexcept {
    return Impl->VehicleTuning;
}

const VehicleTuningStore& PhysicsWorld::GetVehicleTuning() const noexcept {
    return Impl->VehicleTuning;
}

CharacterTuningStore& PhysicsWorld::GetCharacterTuning() noexcept {
    return Impl->CharacterTuning;
}

const CharacterTuningStore& PhysicsWorld::GetCharacterTuning() const noexcept {
    return Impl->CharacterTuning;
}

RagdollTuningStore& PhysicsWorld::GetRagdollTuning() noexcept {
    return Impl->RagdollTuning;
}

const RagdollTuningStore& PhysicsWorld::GetRagdollTuning() const noexcept {
    return Impl->RagdollTuning;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void PhysicsWorld::SyncFromWorld(world::World& TargetWorld, f64 FixedDeltaSeconds) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncFromWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    SyncVehiclesFromWorld(*Impl, Sim, TargetWorld, FixedDeltaSeconds);
    SyncCharactersFromWorld(*Impl, Sim, TargetWorld, FixedDeltaSeconds);
    SyncRagdollsFromWorld(*this, *Impl, Sim, TargetWorld, FixedDeltaSeconds);

    JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
    const bool SurfaceTableChanged = (Sim.AppliedSurfaceRevision != Impl->Surfaces.GetRevision());

    // Remove standalone bodies whose ColliderComponent was disabled/removed or entity died.
    std::vector<u64> StaleKeys;
    for (const auto& [Key, Record] : Sim.BodiesByEntity) {
        if (Record.Owner != BodyOwnerKind::StandaloneCollider) {
            continue;
        }
        const world::EntityId Ent = world::EntityId::Unpack64(Key);
        const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Ent);
        const auto* Col = TargetWorld.TryGet<ColliderComponent>(Ent);
        const auto* Rb = TargetWorld.TryGet<RigidBodyComponent>(Ent);
        const bool RbActive = (Rb == nullptr) || Rb->Enabled;
        if (!TargetWorld.IsAlive(Ent) || Transform == nullptr || Col == nullptr || !Col->Enabled || !RbActive) {
            StaleKeys.push_back(Key);
        }
    }
    std::ranges::sort(StaleKeys);
    for (const u64 Key : StaleKeys) {
        const auto Found = Sim.BodiesByEntity.find(Key);
        if (Found != Sim.BodiesByEntity.end()) {
            if (Found->second.Owner == BodyOwnerKind::StandaloneCollider && !Found->second.BodyId.IsInvalid()) {
                BodyIface.RemoveBody(Found->second.BodyId);
                BodyIface.DestroyBody(Found->second.BodyId);
            }
            Sim.BodiesByEntity.erase(Found);
        }
    }

    bool AddedNewBodies = false;

    // Deterministically iterate alive entities with Transform + Collider in ascending EntityId
    // order.
    TargetWorld.EachDeterministic<world::TransformComponent, ColliderComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Transform, const ColliderComponent& Collider) {
            if (!Collider.Enabled) {
                return;
            }
            const auto* RbPtr = TargetWorld.TryGet<RigidBodyComponent>(Entity);
            if (RbPtr != nullptr && !RbPtr->Enabled) {
                return;
            }

            const u64 EntityKey = Entity.Pack64();
            auto ExistingIt = Sim.BodiesByEntity.find(EntityKey);
            if (ExistingIt != Sim.BodiesByEntity.end() &&
                ExistingIt->second.Owner != BodyOwnerKind::StandaloneCollider) {
                return;
            }

            RigidBodyComponent EffectiveRb{};
            if (RbPtr != nullptr) {
                EffectiveRb = *RbPtr;
            } else {
                EffectiveRb.MotionKind = BodyMotionKind::Static;
                EffectiveRb.Layer = Collider.IsTrigger ? PhysicsLayer::TriggerSensor : PhysicsLayer::StaticWorld;
                EffectiveRb.LinearVelocity = core::Vec3{0.0f, 0.0f, 0.0f};
                EffectiveRb.AngularVelocityRad = core::Vec3{0.0f, 0.0f, 0.0f};
            }
            if (Collider.IsTrigger) {
                EffectiveRb.Layer = PhysicsLayer::TriggerSensor;
            } else if (EffectiveRb.MotionKind == BodyMotionKind::Static && RbPtr == nullptr) {
                EffectiveRb.Layer = PhysicsLayer::StaticWorld;
            }

            const SurfaceMaterialParams& SurfParams = Impl->Surfaces.Get(Collider.Surface);
            const f32 Friction = (Collider.FrictionOverride >= 0.0f) ? Collider.FrictionOverride : SurfParams.Friction;
            const f32 Restitution = (Collider.RestitutionOverride >= 0.0f)
                ? std::clamp(Collider.RestitutionOverride, 0.0f, 1.0f)
                : SurfParams.Restitution;

            const u64 ShapeHash = ComputeColliderShapeHash(Collider, Transform.Scale);
            const u64 SettingsHash = ComputeBodySettingsHash(EffectiveRb, Collider);

            if (ExistingIt == Sim.BodiesByEntity.end()) {
                bool UsedMesh = true;
                JPH::RefConst<JPH::Shape> Shape =
                    BuildJoltShape(Sim, Collider, Transform.Scale, EffectiveRb.MotionKind, &UsedMesh);

                JPH::BodyCreationSettings Settings(
                    Shape,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(Transform.Rotation),
                    ToJoltMotionType(EffectiveRb.MotionKind),
                    ToObjectLayer(EffectiveRb.Layer)
                );
                Settings.mUserData = EntityKey;
                Settings.mIsSensor = Collider.IsTrigger;
                Settings.mFriction = Friction;
                Settings.mRestitution = Restitution;
                Settings.mLinearDamping = std::max(0.0f, EffectiveRb.LinearDamping);
                Settings.mAngularDamping = std::max(0.0f, EffectiveRb.AngularDamping);
                Settings.mGravityFactor = EffectiveRb.GravityFactor;
                Settings.mAllowSleeping = EffectiveRb.AllowSleeping;
                Settings.mMotionQuality = EffectiveRb.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast
                                                                                   : JPH::EMotionQuality::Discrete;
                Settings.mAllowedDOFs = BuildAllowedDofs(EffectiveRb);

                if (EffectiveRb.MotionKind == BodyMotionKind::Dynamic) {
                    Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                    Settings.mMassPropertiesOverride.mMass = std::max(0.05f, EffectiveRb.MassKg);
                    Settings.mLinearVelocity = ToJoltVec3(EffectiveRb.LinearVelocity);
                    Settings.mAngularVelocity = ToJoltVec3(EffectiveRb.AngularVelocityRad);
                }

                const JPH::EActivation Activation = (EffectiveRb.MotionKind == BodyMotionKind::Static)
                    ? JPH::EActivation::DontActivate
                    : JPH::EActivation::Activate;
                const JPH::BodyID CreatedId = BodyIface.CreateAndAddBody(Settings, Activation);
                if (!CreatedId.IsInvalid()) {
                    Sim.BodiesByEntity.emplace(
                        EntityKey,
                        TrackedBodyRecord{
                            .Entity = Entity,
                            .BodyId = CreatedId,
                            .MotionKind = EffectiveRb.MotionKind,
                            .Layer = EffectiveRb.Layer,
                            .Surface = Collider.Surface,
                            .FrictionOverride = Collider.FrictionOverride,
                            .RestitutionOverride = Collider.RestitutionOverride,
                            .IsSensor = Collider.IsTrigger,
                            .Owner = BodyOwnerKind::StandaloneCollider,
                            .ShapeHash = UsedMesh ? ShapeHash : 0ULL,
                            .SettingsHash = SettingsHash,
                            .LastPosition = Transform.Position,
                            .LastRotation = SafeNormalizeQuat(Transform.Rotation),
                            .LastScale = Transform.Scale,
                            .LastLinearVelocity = EffectiveRb.LinearVelocity,
                            .LastAngularVelocity = EffectiveRb.AngularVelocityRad,
                        }
                    );
                    AddedNewBodies = true;
                }
                return;
            }

            TrackedBodyRecord& Record = ExistingIt->second;

            // Rebuild body cleanly if motion kind or sensor flag changed via live patching.
            if (Record.MotionKind != EffectiveRb.MotionKind || Record.IsSensor != Collider.IsTrigger ||
                Record.Layer != EffectiveRb.Layer) {
                BodyIface.RemoveBody(Record.BodyId);
                BodyIface.DestroyBody(Record.BodyId);
                Sim.BodiesByEntity.erase(ExistingIt);

                bool UsedMesh = true;
                JPH::RefConst<JPH::Shape> Shape =
                    BuildJoltShape(Sim, Collider, Transform.Scale, EffectiveRb.MotionKind, &UsedMesh);
                JPH::BodyCreationSettings Settings(
                    Shape,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(Transform.Rotation),
                    ToJoltMotionType(EffectiveRb.MotionKind),
                    ToObjectLayer(EffectiveRb.Layer)
                );
                Settings.mUserData = EntityKey;
                Settings.mIsSensor = Collider.IsTrigger;
                Settings.mFriction = Friction;
                Settings.mRestitution = Restitution;
                Settings.mLinearDamping = std::max(0.0f, EffectiveRb.LinearDamping);
                Settings.mAngularDamping = std::max(0.0f, EffectiveRb.AngularDamping);
                Settings.mGravityFactor = EffectiveRb.GravityFactor;
                Settings.mAllowSleeping = EffectiveRb.AllowSleeping;
                Settings.mMotionQuality = EffectiveRb.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast
                                                                                   : JPH::EMotionQuality::Discrete;
                Settings.mAllowedDOFs = BuildAllowedDofs(EffectiveRb);
                if (EffectiveRb.MotionKind == BodyMotionKind::Dynamic) {
                    Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                    Settings.mMassPropertiesOverride.mMass = std::max(0.05f, EffectiveRb.MassKg);
                    Settings.mLinearVelocity = ToJoltVec3(EffectiveRb.LinearVelocity);
                    Settings.mAngularVelocity = ToJoltVec3(EffectiveRb.AngularVelocityRad);
                }
                const JPH::BodyID RebuiltId = BodyIface.CreateAndAddBody(
                    Settings,
                    (EffectiveRb.MotionKind == BodyMotionKind::Static) ? JPH::EActivation::DontActivate
                                                                       : JPH::EActivation::Activate
                );
                if (!RebuiltId.IsInvalid()) {
                    Sim.BodiesByEntity.emplace(
                        EntityKey,
                        TrackedBodyRecord{
                            .Entity = Entity,
                            .BodyId = RebuiltId,
                            .MotionKind = EffectiveRb.MotionKind,
                            .Layer = EffectiveRb.Layer,
                            .Surface = Collider.Surface,
                            .FrictionOverride = Collider.FrictionOverride,
                            .RestitutionOverride = Collider.RestitutionOverride,
                            .IsSensor = Collider.IsTrigger,
                            .Owner = BodyOwnerKind::StandaloneCollider,
                            .ShapeHash = UsedMesh ? ShapeHash : 0ULL,
                            .SettingsHash = SettingsHash,
                            .LastPosition = Transform.Position,
                            .LastRotation = SafeNormalizeQuat(Transform.Rotation),
                            .LastScale = Transform.Scale,
                            .LastLinearVelocity = EffectiveRb.LinearVelocity,
                            .LastAngularVelocity = EffectiveRb.AngularVelocityRad,
                        }
                    );
                }
                return;
            }

            const bool ShapeChanged = (Record.ShapeHash != ShapeHash);
            if (ShapeChanged) {
                bool UsedMesh = true;
                JPH::RefConst<JPH::Shape> UpdatedShape =
                    BuildJoltShape(Sim, Collider, Transform.Scale, EffectiveRb.MotionKind, &UsedMesh);
                BodyIface.SetShape(Record.BodyId, UpdatedShape, false, JPH::EActivation::Activate);
                Record.ShapeHash = UsedMesh ? ShapeHash : 0ULL;
                Record.LastScale = Transform.Scale;
                Record.Surface = Collider.Surface;
            }

            if (ShapeChanged || Record.SettingsHash != SettingsHash || SurfaceTableChanged) {
                BodyIface.SetFriction(Record.BodyId, Friction);
                BodyIface.SetRestitution(Record.BodyId, Restitution);
                BodyIface.SetGravityFactor(Record.BodyId, EffectiveRb.GravityFactor);
                BodyIface.SetMotionQuality(
                    Record.BodyId,
                    EffectiveRb.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast
                                                             : JPH::EMotionQuality::Discrete
                );
                if (EffectiveRb.MotionKind == BodyMotionKind::Dynamic) {
                    JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), Record.BodyId);
                    if (Lock.Succeeded()) {
                        JPH::Body& JoltBody = Lock.GetBody();
                        JPH::MassProperties MassProps = JoltBody.GetShape()->GetMassProperties();
                        MassProps.ScaleToMass(std::max(0.05f, EffectiveRb.MassKg));
                        JoltBody.GetMotionProperties()->SetMassProperties(BuildAllowedDofs(EffectiveRb), MassProps);
                        JoltBody.GetMotionProperties()->SetLinearDamping(std::max(0.0f, EffectiveRb.LinearDamping));
                        JoltBody.GetMotionProperties()->SetAngularDamping(std::max(0.0f, EffectiveRb.AngularDamping));
                        JoltBody.SetAllowSleeping(EffectiveRb.AllowSleeping);
                    }
                }
                Record.SettingsHash = SettingsHash;
                Record.Surface = Collider.Surface;
                Record.FrictionOverride = Collider.FrictionOverride;
                Record.RestitutionOverride = Collider.RestitutionOverride;
            }

            if (TransformDiffers(Transform.Position, Transform.Rotation, Record.LastPosition, Record.LastRotation)) {
                if (EffectiveRb.MotionKind == BodyMotionKind::Kinematic && FixedDeltaSeconds > 1e-6) {
                    BodyIface.MoveKinematic(
                        Record.BodyId,
                        ToJoltRVec3(Transform.Position),
                        ToJoltQuat(Transform.Rotation),
                        static_cast<f32>(FixedDeltaSeconds)
                    );
                } else {
                    const JPH::EActivation Act = (EffectiveRb.MotionKind == BodyMotionKind::Static)
                        ? JPH::EActivation::DontActivate
                        : JPH::EActivation::Activate;
                    BodyIface.SetPositionAndRotation(
                        Record.BodyId,
                        ToJoltRVec3(Transform.Position),
                        ToJoltQuat(Transform.Rotation),
                        Act
                    );
                }
                Record.LastPosition = Transform.Position;
                Record.LastRotation = SafeNormalizeQuat(Transform.Rotation);
            }

            if (RbPtr != nullptr && EffectiveRb.MotionKind == BodyMotionKind::Dynamic) {
                if (Vec3Differs(RbPtr->LinearVelocity, Record.LastLinearVelocity) ||
                    Vec3Differs(RbPtr->AngularVelocityRad, Record.LastAngularVelocity)) {
                    BodyIface.SetLinearAndAngularVelocity(
                        Record.BodyId,
                        ToJoltVec3(RbPtr->LinearVelocity),
                        ToJoltVec3(RbPtr->AngularVelocityRad)
                    );
                    BodyIface.ActivateBody(Record.BodyId);
                    Record.LastLinearVelocity = RbPtr->LinearVelocity;
                    Record.LastAngularVelocity = RbPtr->AngularVelocityRad;
                }
            }
        }
    );

    if (AddedNewBodies && Sim.BodiesByEntity.size() >= 32u) {
        Sim.JoltSystem.OptimizeBroadPhase();
    }
    Sim.AppliedSurfaceRevision = Impl->Surfaces.GetRevision();
}

void PhysicsWorld::Step(world::World& TargetWorld, f64 FixedDeltaSeconds) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::Step");
    if (!IsInitialized() || FixedDeltaSeconds <= 0.0) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    core::Timer StepTimer;
    Sim.ContactCollector.ClearPending();

    StepCharacters(*this, *Impl, Sim, TargetWorld, FixedDeltaSeconds);
    StepVehiclesPreUpdate(*Impl, Sim, TargetWorld, FixedDeltaSeconds);

    const JPH::EPhysicsUpdateError Error =
        Sim.JoltSystem.Update(static_cast<f32>(FixedDeltaSeconds), 1, Sim.TempAllocator.get(), &Sim.JobAdapter);
    if (Error != JPH::EPhysicsUpdateError::None) {
        PLANA_LOG_WARN("Physics", "Jolt PhysicsSystem::Update reported warning mask 0x{:X}", static_cast<u32>(Error));
    }

    Sim.LastContacts = Sim.ContactCollector.DrainSortedEvents();
    Sim.LastStepDurationMs = StepTimer.ElapsedMillis();
    Sim.LastFixedDeltaSeconds = FixedDeltaSeconds;
    ++Sim.StepsExecuted;
}

void PhysicsWorld::SyncToWorld(world::World& TargetWorld) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncToWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    SyncVehiclesToWorld(*Impl, Sim, TargetWorld);
    SyncCharactersToWorld(*Impl, Sim, TargetWorld);
    SyncRagdollsToWorld(*this, *Impl, Sim, TargetWorld, Sim.LastFixedDeltaSeconds);

    const JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.BodiesByEntity.size());
    for (const auto& [Key, Record] : Sim.BodiesByEntity) {
        if (Record.Owner == BodyOwnerKind::StandaloneCollider && Record.MotionKind != BodyMotionKind::Static) {
            SortedKeys.push_back(Key);
        }
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        auto Found = Sim.BodiesByEntity.find(Key);
        if (Found == Sim.BodiesByEntity.end()) {
            continue;
        }
        TrackedBodyRecord& Record = Found->second;
        const world::EntityId Entity = Record.Entity;
        if (!TargetWorld.IsAlive(Entity)) {
            continue;
        }

        JPH::RVec3 JoltPos{};
        JPH::Quat JoltRot{};
        BodyIface.GetPositionAndRotation(Record.BodyId, JoltPos, JoltRot);
        const core::WorldPos64 NewPos = FromJoltRVec3(JoltPos);
        const core::Quat NewRot = FromJoltQuat(JoltRot);

        if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
            Transform->Position = NewPos;
            Transform->Rotation = NewRot;
        }
        Record.LastPosition = NewPos;
        Record.LastRotation = NewRot;

        if (auto* Rb = TargetWorld.TryGet<RigidBodyComponent>(Entity)) {
            const core::Vec3 LinVel = FromJoltVec3(BodyIface.GetLinearVelocity(Record.BodyId));
            const core::Vec3 AngVel = FromJoltVec3(BodyIface.GetAngularVelocity(Record.BodyId));
            Rb->LinearVelocity = LinVel;
            Rb->AngularVelocityRad = AngVel;
            Record.LastLinearVelocity = LinVel;
            Record.LastAngularVelocity = AngVel;
        }
    }
}

RaycastHit PhysicsWorld::RaycastClosest(const RaycastQuery& Query) const {
    RaycastHit Out{};
    if (!IsInitialized() || !std::isfinite(Query.MaxDistance) || Query.MaxDistance <= 0.0 ||
        !IsFiniteWorldPos(Query.Origin) || !IsFiniteVec3(Query.Direction)) {
        return Out;
    }

    const f32 DirectionLenSq = glm::dot(Query.Direction, Query.Direction);
    if (!std::isfinite(DirectionLenSq) || DirectionLenSq <= 1e-12f) {
        return Out;
    }
    const f64 SafeMaxDist = std::min(Query.MaxDistance, 1.0e6);
    const core::Vec3 UnitDirection = Query.Direction / std::sqrt(DirectionLenSq);
    const core::Vec3 ScaledDirection = UnitDirection * static_cast<f32>(SafeMaxDist);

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
    Out.Distance = Out.Fraction * SafeMaxDist;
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
        !IsFiniteWorldPos(Query.Origin) || !IsFiniteVec3(Query.Direction)) {
        return Hits;
    }

    const f32 DirectionLenSq = glm::dot(Query.Direction, Query.Direction);
    if (!std::isfinite(DirectionLenSq) || DirectionLenSq <= 1e-12f) {
        return Hits;
    }
    const f64 SafeMaxDist = std::min(Query.MaxDistance, 1.0e6);
    const core::Vec3 UnitDirection = Query.Direction / std::sqrt(DirectionLenSq);
    const core::Vec3 ScaledDirection = UnitDirection * static_cast<f32>(SafeMaxDist);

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
        Item.Distance = Item.Fraction * SafeMaxDist;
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
    if (!IsInitialized() || !IsFiniteWorldPos(Query.Start) || !IsFiniteWorldPos(Query.End) ||
        !std::isfinite(Query.Radius)) {
        return Out;
    }

    const JPH::SphereShape ProbeShape(std::clamp(Query.Radius, 0.01f, 1000.0f));
    const core::DVec3 RawDelta = Query.End.OffsetFrom(Query.Start);
    const core::DVec3 Delta = glm::clamp(RawDelta, core::DVec3{-1.0e5}, core::DVec3{1.0e5});
    const JPH::Vec3 SweepVec(static_cast<f32>(Delta.x), static_cast<f32>(Delta.y), static_cast<f32>(Delta.z));

    const JPH::RShapeCast
        Cast(&ProbeShape, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(ToJoltRVec3(Query.Start)), SweepVec);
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
    if (!IsInitialized() || !IsFiniteWorldPos(Query.Start) || !IsFiniteWorldPos(Query.End) ||
        !std::isfinite(Query.Radius) || !std::isfinite(Query.HalfHeight)) {
        return Out;
    }

    const JPH::CapsuleShape ProbeShape(
        std::clamp(Query.HalfHeight, 0.005f, 1000.0f),
        std::clamp(Query.Radius, 0.01f, 1000.0f)
    );
    const core::DVec3 RawDelta = Query.End.OffsetFrom(Query.Start);
    const core::DVec3 Delta = glm::clamp(RawDelta, core::DVec3{-1.0e5}, core::DVec3{1.0e5});
    const JPH::Vec3 SweepVec(static_cast<f32>(Delta.x), static_cast<f32>(Delta.y), static_cast<f32>(Delta.z));

    const JPH::RMat44 StartTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(Query.Rotation), ToJoltRVec3(Query.Start));
    const JPH::RShapeCast Cast(&ProbeShape, JPH::Vec3::sReplicate(1.0f), StartTransform, SweepVec);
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
    if (const auto RagIt = Sim.RagdollsByEntity.find(Entity.Pack64());
        RagIt != Sim.RagdollsByEntity.end() && RagIt->second->RagdollInstance != nullptr) {
        JPH::Ragdoll& Rag = *RagIt->second->RagdollInstance;
        const usize LimbCount = std::max<usize>(1u, Rag.GetBodyCount());
        Rag.AddImpulse(ToJoltVec3(ImpulseNs / static_cast<f32>(LimbCount)));
        return;
    }
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        Sim.JoltSystem.GetBodyInterface().AddImpulse(BodyId, ToJoltVec3(ImpulseNs));
    }
}

void PhysicsWorld::AddImpulseAtPosition(
    world::EntityId Entity,
    const core::Vec3& ImpulseNs,
    const core::WorldPos64& Point
) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    if (const auto RagIt = Sim.RagdollsByEntity.find(Entity.Pack64());
        RagIt != Sim.RagdollsByEntity.end() && RagIt->second->RagdollInstance != nullptr) {
        JPH::Ragdoll& Rag = *RagIt->second->RagdollInstance;
        JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
        JPH::BodyID ClosestBody{};
        f64 BestDistSq = 1.0e18;
        const JPH::RVec3 TargetPt = ToJoltRVec3(Point);
        for (const JPH::BodyID& CandidateId : Rag.GetBodyIDs()) {
            if (CandidateId.IsInvalid()) {
                continue;
            }
            const JPH::RVec3 Diff = BodyIface.GetCenterOfMassPosition(CandidateId) - TargetPt;
            const f64 DistSq = static_cast<f64>(Diff.LengthSq());
            if (DistSq < BestDistSq) {
                BestDistSq = DistSq;
                ClosestBody = CandidateId;
            }
        }
        if (!ClosestBody.IsInvalid()) {
            BodyIface.AddImpulse(ClosestBody, ToJoltVec3(ImpulseNs), TargetPt);
            Rag.Activate();
        }
        return;
    }
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        Sim.JoltSystem.GetBodyInterface().AddImpulse(BodyId, ToJoltVec3(ImpulseNs), ToJoltRVec3(Point));
    }
}

void PhysicsWorld::AddForce(world::EntityId Entity, const core::Vec3& ForceN, bool Activate) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        Sim.JoltSystem.GetBodyInterface().AddForce(
            BodyId,
            ToJoltVec3(ForceN),
            Activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate
        );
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

void PhysicsWorld::SetAngularVelocity(world::EntityId Entity, const core::Vec3& AngularVelocityRad) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    if (!BodyId.IsInvalid()) {
        Sim.JoltSystem.GetBodyInterface().SetAngularVelocity(BodyId, ToJoltVec3(AngularVelocityRad));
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

void PhysicsWorld::TeleportCharacter(
    world::EntityId Entity,
    const core::WorldPos64& Position,
    const core::Quat& Rotation,
    bool ZeroVelocity
) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    if (ZeroVelocity) {
        TeleportTrackedCharacter(Sim, Entity, Position, Rotation);
    } else {
        const auto Found = Sim.CharactersByEntity.find(Entity.Pack64());
        if (Found != Sim.CharactersByEntity.end() && Found->second != nullptr) {
            const core::Quat SafeRot = SafeNormalizeQuat(Rotation);
            Found->second->LastPosition = Position;
            Found->second->LastRotation = SafeRot;
            if (Found->second->Character != nullptr) {
                Found->second->Character->SetPosition(ToJoltRVec3(Position));
                Found->second->Character->SetRotation(ToJoltQuat(SafeRot));
            }
        }
    }
}

std::span<const CollisionContactEvent> PhysicsWorld::GetLastStepContacts() const noexcept {
    if (!IsInitialized()) {
        return {};
    }
    return Impl->Sim->LastContacts;
}

void PhysicsWorld::EmitDebugDraw(
    const world::World& TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPos64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) const {
    if (!IsInitialized()) {
        return;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const f64 MaxDistSq = Settings.MaxDistance * Settings.MaxDistance;

    if (Settings.DrawColliders || Settings.DrawVelocities) {
        const std::vector<world::EntityId> Entities = TargetWorld.GetAliveEntitiesSorted();
        for (const world::EntityId Entity : Entities) {
            if (const auto BodyIt = Sim.BodiesByEntity.find(Entity.Pack64());
                BodyIt != Sim.BodiesByEntity.end() && BodyIt->second.Owner != BodyOwnerKind::StandaloneCollider) {
                continue;
            }
            const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
            const auto* Collider = TargetWorld.TryGet<ColliderComponent>(Entity);
            if (Transform == nullptr || Collider == nullptr || !Collider->Enabled) {
                continue;
            }
            if (Transform->Position.DistanceSquaredTo(ViewOrigin) > MaxDistSq) {
                continue;
            }

            const auto* Rb = TargetWorld.TryGet<RigidBodyComponent>(Entity);
            if (Rb != nullptr && !Rb->Enabled) {
                continue;
            }

            const core::Vec3 AbsScale = glm::max(glm::abs(Transform->Scale), core::Vec3{0.001f});
            const core::WorldPos64 ShapeCenter =
                Transform->Position.Translated(Transform->Rotation * (Collider->LocalOffset * AbsScale));
            const core::Quat ShapeRot = glm::normalize(Transform->Rotation * Collider->LocalRotation);

            if (Settings.DrawColliders) {
                core::Vec4 WireColor{0.25f, 0.90f, 0.45f, 1.0f};
                if (Collider->IsTrigger) {
                    WireColor = core::Vec4{0.95f, 0.78f, 0.20f, 1.0f};
                } else if (Rb != nullptr && Rb->MotionKind == BodyMotionKind::Dynamic) {
                    WireColor = core::Vec4{0.20f, 0.80f, 1.0f, 1.0f};
                } else if (Rb != nullptr && Rb->MotionKind == BodyMotionKind::Kinematic) {
                    WireColor = core::Vec4{0.88f, 0.40f, 1.0f, 1.0f};
                }

                switch (Collider->Shape) {
                    case ColliderShapeKind::Sphere: {
                        const f32 MaxS = std::max({AbsScale.x, AbsScale.y, AbsScale.z});
                        OutDebugDraw.AddWireSphere(ShapeCenter, Collider->Radius * MaxS, WireColor, 16, true, 1);
                        break;
                    }
                    case ColliderShapeKind::Capsule:
                    case ColliderShapeKind::Cylinder: {
                        const f32 Rad = Collider->Radius * std::max(AbsScale.x, AbsScale.z);
                        const f32 HalfH = Collider->HalfHeight * AbsScale.y;
                        const core::Vec3 UpAxis = ShapeRot * core::Vec3{0.0f, 1.0f, 0.0f};
                        const core::Vec3 RightAxis = ShapeRot * core::Vec3{1.0f, 0.0f, 0.0f};
                        const core::Vec3 FwdAxis = ShapeRot * core::Vec3{0.0f, 0.0f, 1.0f};
                        const core::WorldPos64 Top = ShapeCenter.Translated(UpAxis * HalfH);
                        const core::WorldPos64 Bot = ShapeCenter.Translated(-UpAxis * HalfH);
                        DrawWireCircle(OutDebugDraw, Top, RightAxis, FwdAxis, Rad, WireColor, 14);
                        DrawWireCircle(OutDebugDraw, Bot, RightAxis, FwdAxis, Rad, WireColor, 14);
                        OutDebugDraw
                            .AddLine(Top.Translated(RightAxis * Rad), Bot.Translated(RightAxis * Rad), WireColor);
                        OutDebugDraw
                            .AddLine(Top.Translated(-RightAxis * Rad), Bot.Translated(-RightAxis * Rad), WireColor);
                        OutDebugDraw.AddLine(Top.Translated(FwdAxis * Rad), Bot.Translated(FwdAxis * Rad), WireColor);
                        OutDebugDraw.AddLine(Top.Translated(-FwdAxis * Rad), Bot.Translated(-FwdAxis * Rad), WireColor);
                        if (Collider->Shape == ColliderShapeKind::Capsule) {
                            OutDebugDraw.AddWireSphere(Top, Rad, WireColor, 10, true, 1);
                            OutDebugDraw.AddWireSphere(Bot, Rad, WireColor, 10, true, 1);
                        }
                        break;
                    }
                    case ColliderShapeKind::Box:
                    case ColliderShapeKind::ConvexHull:
                    case ColliderShapeKind::StaticTriangleMesh:
                    default: {
                        OutDebugDraw
                            .AddWireBox(ShapeCenter, Collider->HalfExtents * AbsScale, ShapeRot, WireColor, true, 1);
                        break;
                    }
                }
            }

            if (Settings.DrawVelocities && Rb != nullptr && glm::dot(Rb->LinearVelocity, Rb->LinearVelocity) > 0.01f) {
                OutDebugDraw.AddLine(
                    ShapeCenter,
                    ShapeCenter.Translated(Rb->LinearVelocity * 0.25f),
                    core::Vec4{1.0f, 0.35f, 0.20f, 1.0f},
                    true,
                    1
                );
            }
        }
    }

    if (Settings.DrawContacts) {
        for (const CollisionContactEvent& Ev : Sim.LastContacts) {
            if (Ev.ContactPoint.DistanceSquaredTo(ViewOrigin) > MaxDistSq) {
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

    EmitVehicleDebugDraw(Sim, TargetWorld, OutDebugDraw, ViewOrigin, Settings);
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

nlohmann::json PhysicsWorld::Inspect() const {
    if (!IsInitialized()) {
        return nlohmann::json{
            {"subsystem", "plana::physics::PhysicsWorld"},
            {"initialized", false},
        };
    }
    const JoltSimulationState& Sim = *Impl->Sim;

    return nlohmann::json{
        {"subsystem", "plana::physics::PhysicsWorld"},
        {"initialized", true},
        {"double_precision", true},
        {"deterministic", Impl->Config.Deterministic},
        {"gravity", {Impl->Config.Gravity.x, Impl->Config.Gravity.y, Impl->Config.Gravity.z}},
        {"steps_executed", Sim.StepsExecuted},
        {"last_step_ms", Sim.LastStepDurationMs},
        {"total_bodies", GetTotalBodyCount()},
        {"active_bodies", GetActiveBodyCount()},
        {"tracked_entities", Sim.BodiesByEntity.size()},
        {"tracked_vehicles", Sim.VehiclesByEntity.size()},
        {"tracked_characters", Sim.CharactersByEntity.size()},
        {"tracked_ragdolls", Sim.RagdollsByEntity.size()},
        {"vehicles", InspectVehicles(Sim)},
        {"characters", InspectCharacters(Sim)},
        {"ragdolls", InspectRagdolls(Sim)},
        {"last_step_contacts", Sim.LastContacts.size()},
        {"surface_revision", Impl->Surfaces.GetRevision()},
        {"vehicle_tuning_revision", Impl->VehicleTuning.GetRevision()},
        {"character_tuning_revision", Impl->CharacterTuning.GetRevision()},
        {"ragdoll_tuning_revision", Impl->RagdollTuning.GetRevision()},
    };
}

nlohmann::json PhysicsWorld::InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const {
    if (!IsInitialized() || !TargetWorld.IsAlive(Entity)) {
        return nlohmann::json{
            {"subsystem", "plana::physics::PhysicsWorld"},
            {"alive", false},
        };
    }

    const JoltSimulationState& Sim = *Impl->Sim;
    const u64 Key = Entity.Pack64();

    const auto* NameComp = TargetWorld.TryGet<world::NameComponent>(Entity);
    nlohmann::json Out{
        {"subsystem", "plana::physics::PhysicsWorld"},
        {"uuid", TargetWorld.GetUuid(Entity).ToString()},
        {"name", (NameComp != nullptr) ? NameComp->Name : std::string{}},
    };

    if (const auto BodyIt = Sim.BodiesByEntity.find(Key); BodyIt != Sim.BodiesByEntity.end()) {
        const TrackedBodyRecord& Rec = BodyIt->second;
        const bool Active = !Rec.BodyId.IsInvalid() && Sim.JoltSystem.GetBodyInterface().IsActive(Rec.BodyId);
        Out["rigid_body"] = {
            {"jolt_body_id", Rec.BodyId.GetIndexAndSequenceNumber()},
            {"active", Active},
            {"surface", SurfaceTypeToString(Rec.Surface)},
            {"linear_velocity", {Rec.LastLinearVelocity.x, Rec.LastLinearVelocity.y, Rec.LastLinearVelocity.z}},
            {"angular_velocity", {Rec.LastAngularVelocity.x, Rec.LastAngularVelocity.y, Rec.LastAngularVelocity.z}},
        };
    }

    if (const auto CharIt = Sim.CharactersByEntity.find(Key);
        CharIt != Sim.CharactersByEntity.end() && CharIt->second != nullptr) {
        const TrackedCharacterRecord& CharRec = *CharIt->second;
        Out["character"] = {
            {"profile", CharRec.ProfileName},
            {"state", CharacterMovementStateToString(CharRec.CachedState)},
            {"grounded", CharRec.CachedGrounded},
            {"applied_crouch_shape", CharRec.AppliedCrouchShape},
        };
    }

    if (const auto RagIt = Sim.RagdollsByEntity.find(Key);
        RagIt != Sim.RagdollsByEntity.end() && RagIt->second != nullptr) {
        const TrackedRagdollRecord& RagRec = *RagIt->second;
        nlohmann::json LimbsArr = nlohmann::json::array();
        for (const RagdollLimbPose& Limb : RagRec.LimbPoses) {
            LimbsArr.push_back({
                {"bone", asset::HumanoidBoneIdToVrmName(Limb.Bone)},
                {"joint_index", Limb.SkeletonJointIndex},
                {"world_position", {Limb.WorldPosition.X, Limb.WorldPosition.Y, Limb.WorldPosition.Z}},
                {"world_rotation",
                 {Limb.WorldRotation.w, Limb.WorldRotation.x, Limb.WorldRotation.y, Limb.WorldRotation.z}},
            });
        }
        Out["ragdoll"] = {
            {"active_physics", RagRec.RagdollInstance != nullptr},
            {"profile", RagRec.ProfileName},
            {"group_id", RagRec.GroupId},
            {"limbs", std::move(LimbsArr)},
        };
    } else if (const auto* RagComp = TargetWorld.TryGet<RagdollComponent>(Entity)) {
        Out["ragdoll"] = {
            {"active_physics", false},
            {"profile", RagComp->TuningProfile},
            {"state", RagdollStateToString(RagComp->State)},
            {"recovery_timer_sec", RagComp->RecoveryTimerSec},
        };
    }

    return Out;
}

}  // namespace plana::physics
