// PhysicsWorld body sync each tick: building Jolt shapes and bodies from components, stepping, and writing results
// back.

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/asset/Terrain.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"

namespace plana::physics {

namespace {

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

// Half the size of the largest collider: Jolt's inertia of a shape about ten times larger overflows f32.
constexpr f32 MaxHalfSizeM = 1.0e6f;

[[nodiscard]] core::Vec3 LimitToMaxSize(const core::Vec3& Point) noexcept {
    return glm::clamp(Point, core::Vec3{-MaxHalfSizeM}, core::Vec3{MaxHalfSizeM});
}

struct ColliderMeshGeometry {
    std::vector<asset::MeshLease> Leases;
    std::vector<core::Vec3> Positions;
    std::vector<u32> Indices;
};

struct ColliderShape {
    JPH::RefConst<JPH::Shape> Shape;
    std::vector<asset::MeshLease> Meshes;
    asset::TerrainLease Terrain;
};

void AddMeshGeometry(
    JoltSimulationState& Sim,
    const std::string& MeshAssetPath,
    const core::Mat4& ToModel,
    ColliderMeshGeometry& OutGeometry
) {
    asset::MeshLease Lease = Sim.Assets->LoadMeshSync(MeshAssetPath);
    if (const asset::MeshAssetPtr MeshData = Sim.Assets->GetMesh(Lease.Get()); MeshData != nullptr) {
        const u32 FirstVertex = static_cast<u32>(OutGeometry.Positions.size());
        for (const asset::PbrStaticVertex& Vertex : MeshData->Vertices) {
            const core::Vec3 Position{Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]};
            OutGeometry.Positions.emplace_back(ToModel * core::Vec4(Position, 1.0f));
        }
        for (const u32 Index : MeshData->Indices) {
            OutGeometry.Indices.push_back(FirstVertex + Index);
        }
    }
    OutGeometry.Leases.push_back(std::move(Lease));
}

// The path names a mesh or a whole model, like Mesh.mesh_asset_path. Without positions when it could not be loaded.
[[nodiscard]] ColliderMeshGeometry LoadColliderMeshGeometry(
    JoltSimulationState& Sim,
    const std::string& MeshAssetPath
) {
    ColliderMeshGeometry Geometry;
    if (MeshAssetPath.empty()) {
        return Geometry;
    }
    if (asset::IsBuiltinPrimitiveMeshPath(MeshAssetPath)) {
        asset::BuiltinPrimitiveMesh Primitive = asset::BuildBuiltinPrimitiveMesh(MeshAssetPath);
        Geometry.Positions.reserve(Primitive.Vertices.size());
        for (const asset::BuiltinPrimitiveVertex& Vertex : Primitive.Vertices) {
            Geometry.Positions.push_back(Vertex.Position);
        }
        Geometry.Indices = std::move(Primitive.Indices);
        return Geometry;
    }
    if (Sim.Assets == nullptr) {
        return Geometry;
    }
    const asset::CookedModelEntry* const Model = Sim.Assets->FindCookedModel(MeshAssetPath);
    if (Model == nullptr || Model->Nodes.empty()) {
        AddMeshGeometry(Sim, MeshAssetPath, core::Mat4{1.0f}, Geometry);
        return Geometry;
    }
    for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
        if (!Node.MeshLogicalPath.empty()) {
            AddMeshGeometry(Sim, Node.MeshLogicalPath, Node.LocalToModel, Geometry);
        }
    }
    return Geometry;
}

void WarnColliderOnce(JoltSimulationState& Sim, std::string_view MeshPath, std::string_view Problem) {
    if (Sim.WarnedColliderMeshes.emplace(MeshPath).second) {
        PLANA_LOG_WARN("Collider mesh '{}' {}", MeshPath, Problem);
    }
}

[[nodiscard]] JPH::ShapeSettings::ShapeResult CreateTriangleMeshShape(
    JoltSimulationState& Sim,
    std::string_view MeshPath,
    const ColliderMeshGeometry& Geometry,
    const core::Vec3& AbsoluteScale,
    const SurfacePhysicsMaterial* MaterialPtr
) {
    const auto Corner = [&](u32 Index) {
        const core::Vec3 Position = Geometry.Positions[Index] * AbsoluteScale;
        return JPH::Float3(Position.x, Position.y, Position.z);
    };
    const usize TriangleCount = Geometry.Indices.size() / 3u;
    JPH::TriangleList Triangles;
    Triangles.reserve(TriangleCount);
    for (usize Triangle = 0; Triangle < TriangleCount; ++Triangle) {
        const std::span<const u32, 3> Indices{&Geometry.Indices[Triangle * 3u], 3u};
        if (std::ranges::max(Indices) < Geometry.Positions.size()) {
            Triangles.emplace_back(Corner(Indices[0]), Corner(Indices[1]), Corner(Indices[2]), 0u);
        }
    }
    if (const usize Skipped = TriangleCount - Triangles.size(); Skipped > 0u) {
        WarnColliderOnce(Sim, MeshPath, std::format("has {} triangles with out-of-range indices (skipped)", Skipped));
    }
    JPH::PhysicsMaterialList MaterialList;
    MaterialList.push_back(MaterialPtr);
    return JPH::MeshShapeSettings(Triangles, std::move(MaterialList)).Create();
}

[[nodiscard]] JPH::ShapeSettings::ShapeResult CreateHullShape(
    const ColliderMeshGeometry& Geometry,
    const core::Vec3& AbsoluteScale,
    const SurfacePhysicsMaterial* MaterialPtr
) {
    constexpr f32 ConvexRadiusM = 0.02f;
    JPH::Array<JPH::Vec3> HullPoints;
    HullPoints.reserve(Geometry.Positions.size());
    for (const core::Vec3& Position : Geometry.Positions) {
        HullPoints.push_back(ToJoltVec3(LimitToMaxSize(Position * AbsoluteScale)));
    }
    return JPH::ConvexHullShapeSettings(HullPoints, ConvexRadiusM, MaterialPtr).Create();
}

// Without a shape when the mesh cannot be used; the reason is in the log.
[[nodiscard]] ColliderShape BuildMeshColliderShape(
    JoltSimulationState& Sim,
    const ColliderComponent& Collider,
    const core::Vec3& AbsoluteScale,
    BodyMotionKind MotionKind,
    const SurfacePhysicsMaterial* MaterialPtr
) {
    const std::string& MeshPath = Collider.MeshAssetPath.GetPath();
    ColliderMeshGeometry Geometry = LoadColliderMeshGeometry(Sim, MeshPath);
    if (Geometry.Positions.empty()) {
        WarnColliderOnce(Sim, MeshPath, "could not be loaded; using a box collider");
        return ColliderShape{.Meshes = std::move(Geometry.Leases)};
    }
    const bool WantsTriangleMesh = Collider.Shape == ColliderShapeKind::StaticTriangleMesh;
    if (WantsTriangleMesh && MotionKind != BodyMotionKind::Static) {
        WarnColliderOnce(Sim, MeshPath, "is a StaticTriangleMesh on a moving body; using its convex hull");
    }
    const bool AsTriangleMesh =
        WantsTriangleMesh && MotionKind == BodyMotionKind::Static && Geometry.Indices.size() >= 3;
    const JPH::ShapeSettings::ShapeResult Result = AsTriangleMesh
        ? CreateTriangleMeshShape(Sim, MeshPath, Geometry, AbsoluteScale, MaterialPtr)
        : CreateHullShape(Geometry, AbsoluteScale, MaterialPtr);
    if (!Result.IsValid()) {
        WarnColliderOnce(
            Sim,
            MeshPath,
            std::format(
                "failed as a {} ({}); using a box collider",
                AsTriangleMesh ? "triangle mesh" : "convex hull",
                Result.GetError().c_str()
            )
        );
        return ColliderShape{.Meshes = std::move(Geometry.Leases)};
    }
    return ColliderShape{.Shape = Result.Get(), .Meshes = std::move(Geometry.Leases)};
}

// One shape for the whole terrain: a character would stumble over the seams between several.
[[nodiscard]] JPH::ShapeSettings::ShapeResult CreateHeightFieldShape(
    const asset::TerrainAssetData& Terrain,
    const core::Vec3& AbsoluteScale,
    const SurfacePhysicsMaterial* MaterialPtr
) {
    constexpr u32 BlockSize = 4;
    const core::UVec2 Samples{Terrain.Header.SampleCountX, Terrain.Header.SampleCountZ};
    // Jolt's height fields are square; the rest of the square is a hole.
    const u32 Side = std::max(Samples.x, Samples.y);
    std::vector<f32> Heights(static_cast<usize>(Side) * Side, JPH::HeightFieldShapeConstants::cNoCollisionValue);
    for (u32 Z = 0; Z < Samples.y; ++Z) {
        for (u32 X = 0; X < Samples.x; ++X) {
            Heights[static_cast<usize>(Z) * Side + X] = asset::TerrainHeightM(Terrain, X, Z);
        }
    }
    core::Vec3 Corner = asset::TerrainCornerM(Terrain, 0u, 0u);
    Corner.y = 0.0f;
    const core::Vec3 CellSize{Terrain.Header.CellSizeM, 1.0f, Terrain.Header.CellSizeM};
    JPH::HeightFieldShapeSettings
        Settings(Heights.data(), ToJoltVec3(Corner * AbsoluteScale), ToJoltVec3(CellSize * AbsoluteScale), Side);
    Settings.mMaterials.push_back(MaterialPtr);
    Settings.mMaterialIndices.resize(static_cast<usize>(Side - 1u) * (Side - 1u), 0u);
    Settings.mBlockSize = BlockSize;
    Settings.mBitsPerSample = JPH::HeightFieldShapeConstants::cMaxBitsPerSample;
    return Settings.Create();
}

// Without a shape when the terrain cannot be used; the reason is in the log.
[[nodiscard]] ColliderShape BuildTerrainColliderShape(
    JoltSimulationState& Sim,
    const ColliderComponent& Collider,
    const core::Vec3& AbsoluteScale,
    BodyMotionKind MotionKind,
    const SurfacePhysicsMaterial* MaterialPtr
) {
    const std::string& Path = Collider.TerrainAssetPath.GetPath();
    ColliderShape Built;
    if (Sim.Assets != nullptr && !Path.empty()) {
        Built.Terrain = Sim.Assets->LoadTerrainSync(Path);
    }
    const asset::TerrainAssetPtr Terrain =
        Built.Terrain.HoldsSlot() ? Sim.Assets->GetTerrain(Built.Terrain.Get()) : nullptr;
    if (Terrain == nullptr) {
        WarnColliderOnce(Sim, Path, "could not be loaded; using a box collider");
        return Built;
    }
    if (MotionKind != BodyMotionKind::Static) {
        WarnColliderOnce(Sim, Path, "is a terrain on a moving body; using a box collider");
        return Built;
    }
    const JPH::ShapeSettings::ShapeResult Result = CreateHeightFieldShape(*Terrain, AbsoluteScale, MaterialPtr);
    if (Result.IsValid()) {
        Built.Shape = Result.Get();
    } else {
        WarnColliderOnce(Sim, Path, std::format("failed ({}); using a box collider", Result.GetError().c_str()));
    }
    return Built;
}

// The settings passed in are clamped to sizes that Jolt accepts, so a refusal is a defect of this file.
[[nodiscard]] JPH::RefConst<JPH::Shape> CreateShape(const JPH::ShapeSettings& Settings) {
    const JPH::ShapeSettings::ShapeResult Result = Settings.Create();
    PLANA_VERIFY(Result.IsValid(), "Jolt refused a collider shape: {}", Result.GetError().c_str());
    return Result.Get();
}

[[nodiscard]] auto ShapeInputs(const ColliderComponent& Collider) {
    return std::tie(
        Collider.Shape,
        Collider.HalfExtentsM,
        Collider.RadiusM,
        Collider.HalfHeightM,
        Collider.LocalOffsetM,
        Collider.LocalRotation,
        Collider.Surface,
        Collider.MeshAssetPath,
        Collider.TerrainAssetPath
    );
}

[[nodiscard]] ColliderShape BuildJoltShape(
    JoltSimulationState& Sim,
    const ColliderComponent& Collider,
    const core::Vec3& RawScale,
    BodyMotionKind MotionKind
) {
    const core::Vec3 AbsoluteScale{
        std::max(0.001f, std::abs(RawScale.x)),
        std::max(0.001f, std::abs(RawScale.y)),
        std::max(0.001f, std::abs(RawScale.z)),
    };
    const f32 MaxScale = std::max({AbsoluteScale.x, AbsoluteScale.y, AbsoluteScale.z});
    const f32 MaxXzScale = std::max(AbsoluteScale.x, AbsoluteScale.z);
    const SurfacePhysicsMaterial* MaterialPtr = Sim.JoltMaterials.at(static_cast<usize>(Collider.Surface)).GetPtr();

    ColliderShape Built;

    switch (Collider.Shape) {
        case ColliderShapeKind::Sphere: {
            const f32 Radius = std::clamp(Collider.RadiusM * MaxScale, 0.01f, MaxHalfSizeM);
            Built.Shape = CreateShape(JPH::SphereShapeSettings(Radius, MaterialPtr));
            break;
        }
        case ColliderShapeKind::Capsule: {
            const f32 Radius = std::clamp(Collider.RadiusM * MaxXzScale, 0.01f, MaxHalfSizeM);
            const f32 HalfHeight = std::clamp(Collider.HalfHeightM * AbsoluteScale.y, 0.005f, MaxHalfSizeM);
            Built.Shape = CreateShape(JPH::CapsuleShapeSettings(HalfHeight, Radius, MaterialPtr));
            break;
        }
        case ColliderShapeKind::Cylinder: {
            const f32 Radius = std::clamp(Collider.RadiusM * MaxXzScale, 0.01f, MaxHalfSizeM);
            const f32 HalfHeight = std::clamp(Collider.HalfHeightM * AbsoluteScale.y, 0.01f, MaxHalfSizeM);
            const f32 ConvexRadius = std::min(0.05f, std::min(Radius, HalfHeight) * 0.45f);
            Built.Shape = CreateShape(JPH::CylinderShapeSettings(HalfHeight, Radius, ConvexRadius, MaterialPtr));
            break;
        }
        case ColliderShapeKind::ConvexHull:
        case ColliderShapeKind::StaticTriangleMesh: {
            Built = BuildMeshColliderShape(Sim, Collider, AbsoluteScale, MotionKind, MaterialPtr);
            break;
        }
        case ColliderShapeKind::Terrain: {
            Built = BuildTerrainColliderShape(Sim, Collider, AbsoluteScale, MotionKind, MaterialPtr);
            break;
        }
        case ColliderShapeKind::Box:
            break;
    }

    if (Built.Shape == nullptr) {
        const core::Vec3 ScaledHalf =
            glm::clamp(glm::abs(Collider.HalfExtentsM) * AbsoluteScale, core::Vec3{0.01f}, core::Vec3{MaxHalfSizeM});
        const f32 MinAxis = std::min({ScaledHalf.x, ScaledHalf.y, ScaledHalf.z});
        const f32 ConvexRadius = std::min(0.05f, MinAxis * 0.45f);
        Built.Shape = CreateShape(JPH::BoxShapeSettings(ToJoltVec3(ScaledHalf), ConvexRadius, MaterialPtr));
    }

    if (Collider.LocalOffsetM != core::Vec3{0.0f} || Collider.LocalRotation != core::Quat{1.0f, 0.0f, 0.0f, 0.0f}) {
        Built.Shape = CreateShape(
            JPH::RotatedTranslatedShapeSettings(
                ToJoltVec3(LimitToMaxSize(Collider.LocalOffsetM * AbsoluteScale)),
                ToJoltQuat(Collider.LocalRotation),
                Built.Shape
            )
        );
    }
    return Built;
}

}  // namespace

JPH::BodyCreationSettings MakeStandaloneBodySettings(
    const JPH::RefConst<JPH::Shape>& Shape,
    world::EntityId Entity,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation,
    const AppliedBodySettings& Applied,
    u8 LayerIndex,
    bool IsSensor
) {
    const auto& RigidBody = Applied.Body;
    const auto BroadPhase =
        RigidBody.MotionKind == BodyMotionKind::Static ? BroadPhaseLayers::NonMoving : BroadPhaseLayers::Moving;
    JPH::BodyCreationSettings Settings(
        Shape,
        ToJoltRVec3(Position),
        ToJoltQuat(Rotation),
        ToJoltMotionType(RigidBody.MotionKind),
        EncodeObjectLayer(LayerIndex, BroadPhase)
    );
    Settings.mUserData = Entity.Pack64();
    Settings.mIsSensor = IsSensor;
    Settings.mFriction = Applied.Friction;
    Settings.mRestitution = Applied.Restitution;
    Settings.mLinearDamping = RigidBody.LinearDampingPerSec;
    Settings.mAngularDamping = RigidBody.AngularDampingPerSec;
    Settings.mGravityFactor = RigidBody.GravityFactor;
    Settings.mAllowSleeping = RigidBody.AllowSleeping;
    Settings.mMotionQuality =
        RigidBody.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
    Settings.mAllowedDOFs = BuildAllowedDofs(Applied.Locked);
    if (RigidBody.MotionKind != BodyMotionKind::Static) {
        Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        Settings.mMassPropertiesOverride.mMass = RigidBody.MassKg;
    }
    return Settings;
}

namespace {

template <typename SourceType>
bool IsMovedByPhysics(const SourceType& TargetWorld, world::EntityId Entity) {
    if (TargetWorld.IsSteeredElsewhere(Entity)) {
        return false;
    }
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

// Several requests for one entity: the last one counts.
template <typename RequestType>
[[nodiscard]] std::map<world::EntityId, RequestType> TakeLastRequestPerEntity(PhysicsSourceWorld& TargetWorld) {
    std::map<world::EntityId, RequestType> Requests;
    for (const RequestType& Request : TargetWorld.TakeRequests<RequestType>()) {
        if (const world::EntityId Entity = TargetWorld.Resolve(Request.Target); Entity.IsValid()) {
            Requests.insert_or_assign(Entity, Request);
        }
    }
    return Requests;
}

void WakeBodiesTouching(JoltSimulationState& Sim, JPH::BodyID BodyId) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    JPH::AABox Bounds = BodyInterface.GetTransformedShape(BodyId).GetWorldSpaceBounds();
    Bounds.ExpandBy(JPH::Vec3::sReplicate(Sim.JoltSystem.GetPhysicsSettings().mSpeculativeContactDistance));
    BodyInterface.ActivateBodiesInAABox(Bounds, JPH::BroadPhaseLayerFilter{}, JPH::ObjectLayerFilter{});
}

// Puts a body somewhere else at once. The bodies that rested on it, and those it now touches, wake with it.
void PlaceBody(
    JoltSimulationState& Sim,
    TrackedBodyRecord& Record,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation
) {
    WakeBodiesTouching(Sim, Record.BodyId);
    Sim.JoltSystem.GetBodyInterface().SetPositionAndRotation(
        Record.BodyId,
        ToJoltRVec3(Position),
        ToJoltQuat(Rotation),
        JPH::EActivation::DontActivate
    );
    WakeBodiesTouching(Sim, Record.BodyId);
    Record.LastPosition = Position;
    Record.LastRotation = Rotation;
}

void ApplyTeleportRequests(JoltSimulationState& Sim, PhysicsSourceWorld TargetWorld) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    for (const auto& [Entity, Request] : TakeLastRequestPerEntity<TeleportRequest>(TargetWorld)) {
        const auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(Entity);
        const bool SteeredElsewhere = TargetWorld.IsSteeredElsewhere(Entity);
        if (SteeredElsewhere && !TargetWorld.IsHost()) {
            continue;  // the host sends the place
        }
        if (!SteeredElsewhere &&
            (!IsMovedByPhysics(TargetWorld, Entity) || (RagdollRun != nullptr && RagdollRun->IsPhysicsActive()))) {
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
            PlaceBody(Sim, Body->second, Request.Position, Rotation);
            BodyInterface.SetLinearAndAngularVelocity(Body->second.BodyId, JPH::Vec3::sZero(), JPH::Vec3::sZero());
            if (auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity)) {
                *BodyRun = RigidBodyRuntimeComponent{.HadBody = true};
            }
        }
        if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
            auto Transform = *CurrentTransform;
            Transform.Position = Request.Position;
            Transform.Rotation = Rotation;
            Transform.MarkTeleported();
            TargetWorld.Set(Entity, Transform);
        }
    }
}

void ApplyVelocityRequests(JoltSimulationState& Sim, PhysicsSourceWorld TargetWorld) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    for (const auto& [Entity, Request] : TakeLastRequestPerEntity<SetBodyVelocityRequest>(TargetWorld)) {
        const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
        const auto Body = Sim.BodiesByEntity.find(Entity);
        if (TargetWorld.IsSteeredElsewhere(Entity)) {
            continue;
        }
        if (RigidBody == nullptr || RigidBody->MotionKind != BodyMotionKind::Dynamic ||
            Body == Sim.BodiesByEntity.end() || Body->second.Owner != BodyOwnerKind::StandaloneCollider) {
            PLANA_LOG_WARN(
                "SetBodyVelocityRequest: entity {} has no dynamic rigid body (a kinematic body's velocity comes from "
                "how it moves; a character's from its CharacterController)",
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

void DestroyStandaloneBody(JoltSimulationState& Sim, world::EntityId Entity) {
    const auto Found = Sim.BodiesByEntity.find(Entity);
    WakeBodiesTouching(Sim, Found->second.BodyId);
    RemoveBody(Sim, Found->second);
    Sim.BodiesByEntity.erase(Found);
}

// A body that has not moved yet has no velocity of its own to go on with.
[[nodiscard]] bool WaitsForFirstStep(const JoltSimulationState& Sim, const TrackedBodyRecord& Record) {
    return Record.StepsWhenAdded == Sim.Carried.StepsExecuted;
}

// Before the body is destroyed; made again, it starts with its initial velocity if it never moved.
void KeepVelocityIfMoved(JoltSimulationState& Sim, PhysicsSourceWorld TargetWorld, world::EntityId Entity) {
    if (auto* const BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity);
        BodyRun != nullptr && WaitsForFirstStep(Sim, Sim.BodiesByEntity.at(Entity))) {
        BodyRun->HadBody = false;
    }
}

struct WantedBody {
    AppliedBodySettings Settings;
    core::StringId Layer;
    u8 LayerIndex = CompiledPhysicsLayers::DefaultIndex;
    bool IsSensor = false;
};

[[nodiscard]] WantedBody ReadWantedBody(
    const PhysicsWorld::ImplState& State,
    const PhysicsSourceWorld& TargetWorld,
    world::EntityId Entity,
    const ColliderComponent& Collider
) {
    const SurfaceMaterialParams& Surface = State.Surfaces.Get(Collider.Surface);
    WantedBody Wanted;
    Wanted.Settings.Body.MotionKind = BodyMotionKind::Static;
    Wanted.Settings.Friction = Collider.OverrideFriction >= 0.0f ? Collider.OverrideFriction : Surface.Friction;
    Wanted.Settings.Restitution =
        Collider.OverrideRestitution >= 0.0f ? Collider.OverrideRestitution : Surface.Restitution;
    Wanted.Layer = Collider.Layer.IsEmpty() ? DefaultPhysicsLayer : Collider.Layer;
    Wanted.LayerIndex = State.ResolveLayerIndex(Wanted.Layer);
    Wanted.IsSensor = TargetWorld.TryGet<SensorComponent>(Entity) != nullptr;
    if (const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity)) {
        Wanted.Settings.Body = *RigidBody;
        if (const auto* Locked = TargetWorld.TryGet<LockedAxesComponent>(Entity)) {
            Wanted.Settings.Locked = *Locked;
        }
        if (BuildAllowedDofs(Wanted.Settings.Locked) == JPH::EAllowedDOFs::None) {
            Wanted.Settings.Body.MotionKind = BodyMotionKind::Static;
        }
        if (Wanted.Settings.Body.MotionKind == BodyMotionKind::Dynamic && TargetWorld.IsSteeredElsewhere(Entity)) {
            Wanted.Settings.Body.MotionKind = BodyMotionKind::Kinematic;
        }
    }
    return Wanted;
}

[[nodiscard]] bool CreateStandaloneBody(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider,
    const WantedBody& Wanted,
    RigidBodyRuntimeComponent* BodyRun
) {
    const RigidBodyComponent& RigidBody = Wanted.Settings.Body;
    ColliderShape Built = BuildJoltShape(Sim, Collider, Transform.Scale, RigidBody.MotionKind);
    const JPH::BodyCreationSettings Settings = MakeStandaloneBodySettings(
        Built.Shape,
        Entity,
        Transform.Position,
        Transform.Rotation,
        Wanted.Settings,
        Wanted.LayerIndex,
        Wanted.IsSensor
    );
    const JPH::EActivation Activation =
        (RigidBody.MotionKind == BodyMotionKind::Static) ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const JPH::BodyID CreatedId = BodyInterface.CreateAndAddBody(Settings, Activation);
    if (CreatedId.IsInvalid()) {
        if (!Sim.WarnedOutOfBodies) {
            Sim.WarnedOutOfBodies = true;
            PLANA_LOG_ERROR(
                "Entity {} gets no physics body: all {} are in use; raise max_physics_bodies in plana_project.json",
                Entity.Pack64(),
                Sim.JoltSystem.GetMaxBodies()
            );
        }
        return false;
    }
    if (RigidBody.MotionKind == BodyMotionKind::Dynamic) {
        const bool Resumes = BodyRun != nullptr && BodyRun->HadBody;
        // Limits the speeds to what Jolt accepts, which velocities in the creation settings must already meet.
        BodyInterface.SetLinearAndAngularVelocity(
            CreatedId,
            ToJoltVec3(Resumes ? BodyRun->LinearVelocityMps : RigidBody.InitialLinearVelocityMps),
            ToJoltVec3(Resumes ? BodyRun->AngularVelocityRadPerSec : RigidBody.InitialAngularVelocityRadPerSec)
        );
    }
    if (BodyRun != nullptr) {
        BodyRun->HadBody = true;
    }
    Sim.BodiesByEntity.emplace(
        Entity,
        TrackedBodyRecord{
            .Entity = Entity,
            .BodyId = CreatedId,
            .Layer = Wanted.Layer,
            .LayerIndex = Wanted.LayerIndex,
            .IsSensor = Wanted.IsSensor,
            .Owner = BodyOwnerKind::StandaloneCollider,
            .ShapeMeshes = std::move(Built.Meshes),
            .ShapeTerrain = std::move(Built.Terrain),
            .LastCollider = Collider,
            .LastSettings = Wanted.Settings,
            .LastPosition = Transform.Position,
            .LastRotation = SafeNormalizeQuat(Transform.Rotation),
            .LastScale = Transform.Scale,
            .StepsWhenAdded = Sim.Carried.StepsExecuted,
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
        if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
            auto Edited = *Transform;
            Edited.MarkTeleported();
            TargetWorld.Set(Entity, Edited);
        }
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

void ApplyStartedRagdolls(JoltSimulationState& Sim, PhysicsSourceWorld TargetWorld) {
    for (const auto& [Entity, InheritedVelocity] : Sim.StartedRagdolls) {
        if (auto* RagdollRun = TargetWorld.TryGetOrAddRuntime<RagdollRuntimeComponent>(Entity)) {
            RagdollRun->State = RagdollState::ActivePhysics;
            RagdollRun->ActiveTimerSec = 0.0f;
            RagdollRun->SettledTimerSec = 0.0f;
            RagdollRun->RecoveryTimerSec = 0.0f;
            RagdollRun->MaxLimbLinearSpeedMps = glm::length(InheritedVelocity);
        }
        if (auto* CharacterRun = TargetWorld.TryGetOrAddRuntime<CharacterControllerRuntimeComponent>(Entity)) {
            CharacterRun->State = CharacterMovementState::Ragdoll;
            CharacterRun->IsGrounded = false;
            CharacterRun->VelocityMps = InheritedVelocity;
        }
    }
    Sim.StartedRagdolls.clear();
}

void RefreshPhysicsLayers(PhysicsWorld::ImplState& State, PhysicsSourceWorld TargetWorld) {
    const u64 IncomingLayersRevision = TargetWorld.GetTuningRevision<PhysicsLayersTuningParams>();
    if (State.LayersRevision != IncomingLayersRevision) {
        State.LayerTuning = TargetWorld.GetResource<PhysicsLayersTuningParams>();
        State.CompiledLayers = CompiledPhysicsLayers::Compile(State.LayerTuning);
        State.LayersRevision = IncomingLayersRevision;
        std::scoped_lock Lock(State.WarnedLayersMutex);
        State.WarnedUnknownLayers.clear();
    }
}

void DestroyStaleStandaloneBodies(JoltSimulationState& Sim, PhysicsSourceWorld TargetWorld) {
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
        KeepVelocityIfMoved(Sim, TargetWorld, Entity);
        DestroyStandaloneBody(Sim, Entity);
    }
}

void UpdateBodySettings(JoltSimulationState& Sim, TrackedBodyRecord& Record, const AppliedBodySettings& Applied) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    BodyInterface.SetFriction(Record.BodyId, Applied.Friction);
    BodyInterface.SetRestitution(Record.BodyId, Applied.Restitution);
    BodyInterface.SetGravityFactor(Record.BodyId, Applied.Body.GravityFactor);
    BodyInterface.SetMotionQuality(
        Record.BodyId,
        Applied.Body.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete
    );
    if (Record.MotionKind() == BodyMotionKind::Dynamic) {
        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), Record.BodyId);
        if (Lock.Succeeded()) {
            JPH::Body& JoltBody = Lock.GetBody();
            JPH::MassProperties MassProps = JoltBody.GetShape()->GetMassProperties();
            MassProps.ScaleToMass(Applied.Body.MassKg);
            JoltBody.GetMotionProperties()->SetMassProperties(BuildAllowedDofs(Applied.Locked), MassProps);
            JoltBody.GetMotionProperties()->SetLinearDamping(Applied.Body.LinearDampingPerSec);
            JoltBody.GetMotionProperties()->SetAngularDamping(Applied.Body.AngularDampingPerSec);
            JoltBody.SetAllowSleeping(Applied.Body.AllowSleeping);
        }
    }
    const RigidBodyComponent& Last = Record.LastSettings.Body;
    if (Record.MotionKind() == BodyMotionKind::Dynamic && WaitsForFirstStep(Sim, Record) &&
        (Last.InitialLinearVelocityMps != Applied.Body.InitialLinearVelocityMps ||
         Last.InitialAngularVelocityRadPerSec != Applied.Body.InitialAngularVelocityRadPerSec)) {
        BodyInterface.SetLinearAndAngularVelocity(
            Record.BodyId,
            ToJoltVec3(Applied.Body.InitialLinearVelocityMps),
            ToJoltVec3(Applied.Body.InitialAngularVelocityRadPerSec)
        );
    }
    // A body that fell asleep under the old rules may have to move under the new ones, such as an axis set free.
    if (Record.LastSettings.Body != Applied.Body || Record.LastSettings.Locked != Applied.Locked) {
        BodyInterface.ActivateBody(Record.BodyId);
    }
    Record.LastSettings = Applied;
}

void FollowTransform(
    JoltSimulationState& Sim,
    TrackedBodyRecord& Record,
    const world::TransformComponent& Transform,
    f32 FixedDeltaSec
) {
    const BodyMotionKind MotionKind = Record.MotionKind();
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const core::Quat Rotation = SafeNormalizeQuat(Transform.Rotation);
    if (MotionKind != BodyMotionKind::Dynamic &&
        (Transform.Position != Record.LastPosition || Rotation != Record.LastRotation)) {
        if (MotionKind == BodyMotionKind::Kinematic && FixedDeltaSec > 1e-6f) {
            BodyInterface
                .MoveKinematic(Record.BodyId, ToJoltRVec3(Transform.Position), ToJoltQuat(Rotation), FixedDeltaSec);
            Record.KinematicMoving = true;
            Record.LastPosition = Transform.Position;
            Record.LastRotation = Rotation;
        } else {
            PlaceBody(Sim, Record, Transform.Position, Rotation);
        }
    } else if (Record.KinematicMoving) {
        if (MotionKind == BodyMotionKind::Kinematic) {
            BodyInterface.SetLinearAndAngularVelocity(Record.BodyId, JPH::Vec3::sZero(), JPH::Vec3::sZero());
        }
        Record.KinematicMoving = false;
    }
}

void UpdateStandaloneBody(
    JoltSimulationState& Sim,
    TrackedBodyRecord& Record,
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider,
    const AppliedBodySettings& Settings,
    f32 FixedDeltaSec
) {
    const auto IsSwapped = [&Sim](const auto& Lease) {
        return Lease.HoldsSlot() && Sim.Assets->GetState(Lease.Get()) == asset::AssetLoadState::Unloaded;
    };
    const bool AssetSwapped = IsSwapped(Record.ShapeTerrain) || std::ranges::any_of(Record.ShapeMeshes, IsSwapped);
    const bool ShapeChanged = AssetSwapped || Record.LastScale != Transform.Scale ||
        ShapeInputs(Record.LastCollider) != ShapeInputs(Collider);
    if (ShapeChanged) {
        ColliderShape Built = BuildJoltShape(Sim, Collider, Transform.Scale, Settings.Body.MotionKind);
        WakeBodiesTouching(Sim, Record.BodyId);
        Sim.JoltSystem.GetBodyInterface().SetShape(Record.BodyId, Built.Shape, false, JPH::EActivation::Activate);
        WakeBodiesTouching(Sim, Record.BodyId);
        Record.ShapeMeshes = std::move(Built.Meshes);
        Record.ShapeTerrain = std::move(Built.Terrain);
        Record.LastCollider = Collider;
        Record.LastScale = Transform.Scale;
    }
    if (ShapeChanged || Record.LastSettings != Settings) {
        UpdateBodySettings(Sim, Record, Settings);
    }
    FollowTransform(Sim, Record, Transform, FixedDeltaSec);
}

// Returns true when it added a body to Jolt.
[[nodiscard]] bool SyncStandaloneCollider(
    PhysicsWorld::ImplState& State,
    PhysicsSourceWorld TargetWorld,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider,
    f32 FixedDeltaSec
) {
    JoltSimulationState& Sim = *State.Sim;
    const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
    if (!Collider.Enabled || (RigidBody != nullptr && !RigidBody->Enabled)) {
        return false;
    }
    const auto Existing = Sim.BodiesByEntity.find(Entity);
    TrackedBodyRecord* Record = Existing != Sim.BodiesByEntity.end() ? &Existing->second : nullptr;
    if (Record != nullptr && Record->Owner != BodyOwnerKind::StandaloneCollider) {
        return false;
    }
    const WantedBody Wanted = ReadWantedBody(State, TargetWorld, Entity, Collider);
    if (Record != nullptr &&
        (Record->MotionKind() != Wanted.Settings.Body.MotionKind || Record->IsSensor != Wanted.IsSensor ||
         Record->Layer != Wanted.Layer || Record->LayerIndex != Wanted.LayerIndex)) {
        KeepVelocityIfMoved(Sim, TargetWorld, Entity);
        DestroyStandaloneBody(Sim, Entity);
        Record = nullptr;
    }
    if (Record == nullptr) {
        auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity);
        return CreateStandaloneBody(Sim, Entity, Transform, Collider, Wanted, BodyRun);
    }
    UpdateStandaloneBody(Sim, *Record, Transform, Collider, Wanted.Settings, FixedDeltaSec);
    return false;
}

}  // namespace

void PhysicsWorld::SyncFromWorld(PhysicsSourceWorld TargetWorld, f32 FixedDeltaSec) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncFromWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    Sim.Carried.TickDeltaSec = FixedDeltaSec;
    Sim.Synced.emplace(TargetWorld);

    ApplyStartedRagdolls(Sim, TargetWorld);
    RefreshPhysicsLayers(*Impl, TargetWorld);
    SyncCharactersFromWorld(Sim, TargetWorld);
    SyncRagdollsFromWorld(*this, Sim, TargetWorld, FixedDeltaSec);

    Impl->Surfaces = TargetWorld.GetResource<SurfaceMaterialsTuningParams>();
    Impl->SurfacesRevision = TargetWorld.GetTuningRevision<SurfaceMaterialsTuningParams>();

    DestroyStaleStandaloneBodies(Sim, TargetWorld);
    bool AddedNewBodies = false;
    TargetWorld.Each<world::TransformComponent, ColliderComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Transform, const ColliderComponent& Collider) {
            if (SyncStandaloneCollider(*Impl, TargetWorld, Entity, Transform, Collider, FixedDeltaSec)) {
                AddedNewBodies = true;
            }
        }
    );

    if (AddedNewBodies && Sim.BodiesByEntity.size() >= 32u) {
        Sim.JoltSystem.OptimizeBroadPhase();
    }

    ApplyTeleportRequests(Sim, TargetWorld);
    if (FixedDeltaSec > 0.0f) {
        ApplyVelocityRequests(Sim, TargetWorld);
    }
}

namespace {

i32 JoltCollisionSteps(f32 StepSec) noexcept {
    constexpr f64 MaxStableCollisionStepHz = 60.0;
    constexpr f64 RoundingSlack = 1.0e-4;
    return std::max(
        1,
        static_cast<i32>(std::ceil((static_cast<f64>(StepSec) * MaxStableCollisionStepHz) - RoundingSlack))
    );
}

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
    const QueryBodyExclusionFilter BodyFilter(Sim.Synced, Filter, SensorBody);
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

void ApplyBuoyancy(
    JoltSimulationState& Sim,
    JPH::BodyID BodyId,
    std::optional<f32> FixedDensityKgPerCubicM,
    const BodyBuoyancyRequest& Water,
    const core::Vec3& GravityMps2,
    f32 DeltaSec
) {
    constexpr f32 WaterDensityKgPerCubicM = 1000.0f;
    constexpr f32 LinearDrag = 0.5f;
    constexpr f32 AngularDrag = 0.5f;
    constexpr f32 WaveDampingPerSec = 1.0f;
    JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), BodyId);
    // On level water a body at rest stays asleep, or everything that floats would be simulated for ever.
    if (!Lock.Succeeded() || !Lock.GetBody().IsDynamic() || !(Lock.GetBody().IsActive() || Water.WaterHasWaves)) {
        return;
    }
    JPH::Body& Body = Lock.GetBody();
    f32 VolumeCubicM = 0.0f;
    f32 SubmergedCubicM = 0.0f;
    JPH::Vec3 CenterOfBuoyancy = JPH::Vec3::sZero();
    Body.GetSubmergedVolume(
        ToJoltRVec3(Water.WaterSurface),
        ToJoltVec3(Water.WaterNormal),
        VolumeCubicM,
        SubmergedCubicM,
        CenterOfBuoyancy
    );
    if (SubmergedCubicM <= 0.0f) {
        return;
    }
    if (!Body.IsActive()) {
        Sim.JoltSystem.GetBodyInterfaceNoLock().ActivateBody(BodyId);
    }
    const f32 InverseMass = Body.GetMotionProperties()->GetInverseMass();
    const f32 DensityKgPerCubicM = FixedDensityKgPerCubicM.value_or(1.0f / (InverseMass * VolumeCubicM));
    const f32 WaterToBodyDensity = WaterDensityKgPerCubicM / DensityKgPerCubicM;
    const f32 SubmergedFraction = SubmergedCubicM / VolumeCubicM;
    const JPH::Vec3 WaterVelocity = ToJoltVec3(Water.WaterVelocityMps);
    // On its way up a body can hang almost still for a moment, which Jolt takes for rest.
    if (Water.WaterHasWaves || (WaterToBodyDensity > 1.0f && SubmergedFraction > 0.99f)) {
        Body.ResetSleepTimer();
    }
    // Jolt drags the whole body however little of it is in the water, so the drag is scaled to the part that is.
    Body.ApplyBuoyancyImpulse(
        VolumeCubicM,
        SubmergedCubicM,
        CenterOfBuoyancy,
        WaterToBodyDensity,
        LinearDrag * SubmergedFraction,
        AngularDrag,
        WaterVelocity,
        ToJoltVec3(GravityMps2),
        DeltaSec
    );
    // That drag fades with the square of the speed. The waves a body makes also stop its slow bobbing.
    const f32 Damping = std::min(WaveDampingPerSec * DeltaSec * WaterToBodyDensity * SubmergedFraction, 1.0f);
    Body.AddImpulse((WaterVelocity - Body.GetLinearVelocity()) * (Damping / InverseMass));
}

void ApplyBuoyancy(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const BodyBuoyancyRequest& Water,
    const core::Vec3& GravityMps2,
    f32 DeltaSec
) {
    const auto Ragdoll = Sim.RagdollsByEntity.find(Entity);
    if (Ragdoll == Sim.RagdollsByEntity.end()) {
        ApplyBuoyancy(Sim, Sim.FindBodyId(Entity), std::nullopt, Water, GravityMps2, DeltaSec);
        return;
    }
    // The capsules of a ragdoll are thinner than the person, so their volume does not say how it floats. Lighter
    // than a person is, for the air in lungs and clothes.
    constexpr f32 PersonDensityKgPerCubicM = 850.0f;
    for (const JPH::BodyID Limb : Ragdoll->second->RagdollInstance->GetBodyIDs()) {
        ApplyBuoyancy(Sim, Limb, PersonDensityKgPerCubicM, Water, GravityMps2, DeltaSec);
    }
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
    for (const BodyBuoyancyRequest& Water : TargetWorld.TakeRequests<BodyBuoyancyRequest>()) {
        ApplyBuoyancy(Sim, TargetWorld.Resolve(Water.Target), Water, Impl->Config.Gravity, FixedDeltaSec);
    }
    StepCharacters(*Impl, Sim, TargetWorld, FixedDeltaSec);

    const JPH::EPhysicsUpdateError Error =
        Sim.JoltSystem
            .Update(FixedDeltaSec, JoltCollisionSteps(FixedDeltaSec), Sim.TempAllocator.get(), &Sim.JobAdapter);
    Sim.JobAdapter.WaitForDispatchedJobs();
    WarnNearCapacity(Sim, Impl->Config, Error);

    Sim.Carried.LastContacts = Sim.ContactCollector.DrainSortedEvents();
    for (CollisionMessage& Contact : Sim.Carried.LastContacts) {
        Contact.EntityA.Id = TargetWorld.GetUuid(Contact.EntityA.Entity);
        Contact.EntityB.Id = TargetWorld.GetUuid(Contact.EntityB.Entity);
        TargetWorld.WriteMessage(Contact);
    }
    UpdateSensors(*Impl, Sim, TargetWorld);
    Sim.LastStepDurationMs = StepTimer.ElapsedMs();
    ++Sim.Carried.StepsExecuted;
}

void PhysicsWorld::SyncToWorld(PhysicsResultWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncToWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    SyncCharactersToWorld(Sim, TargetWorld);
    SyncRagdollsToWorld(*this, Sim, TargetWorld, Sim.Carried.TickDeltaSec);

    const JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    for (auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (Record.Owner != BodyOwnerKind::StandaloneCollider || Record.MotionKind() == BodyMotionKind::Static ||
            !TargetWorld.IsAlive(Entity)) {
            continue;
        }
        if (Record.MotionKind() == BodyMotionKind::Dynamic) {
            JPH::RVec3 JoltPosition{};
            JPH::Quat JoltRotation{};
            BodyInterface.GetPositionAndRotation(Record.BodyId, JoltPosition, JoltRotation);
            const core::WorldPosition64 NewPosition = FromJoltRVec3(JoltPosition);
            const core::Quat NewRotation = FromJoltQuat(JoltRotation);
            if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
                auto Transform = *CurrentTransform;
                Transform.Position = NewPosition;
                Transform.Rotation = NewRotation;
                TargetWorld.Set(Entity, Transform);
            }
            Record.LastPosition = NewPosition;
            Record.LastRotation = NewRotation;
        }

        if (auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity)) {
            BodyRun->LinearVelocityMps = FromJoltVec3(BodyInterface.GetLinearVelocity(Record.BodyId));
            BodyRun->AngularVelocityRadPerSec = FromJoltVec3(BodyInterface.GetAngularVelocity(Record.BodyId));
        }
    }
}

}  // namespace plana::physics
