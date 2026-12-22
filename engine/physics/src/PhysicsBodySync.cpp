// PhysicsWorld body sync each tick: building Jolt shapes and bodies from components, stepping, and writing results
// back.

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

[[nodiscard]] bool TransformDiffers(
    const core::WorldPosition64& PositionA,
    const core::Quat& RotationA,
    const core::WorldPosition64& PositionB,
    const core::Quat& RotationB
) noexcept {
    return PositionA != PositionB || SafeNormalizeQuat(RotationA) != SafeNormalizeQuat(RotationB);
}

struct ColliderMeshGeometry {
    asset::MeshLease Lease;
    std::vector<core::Vec3> Positions;
    std::vector<u32> Indices;
};

struct ColliderShape {
    JPH::RefConst<JPH::Shape> Shape;
    asset::MeshLease Mesh;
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
    OutGeometry.Lease = Sim.Assets->LoadMeshSync(MeshAssetPath);
    const asset::MeshAssetPtr MeshData = Sim.Assets->GetMesh(OutGeometry.Lease.Get());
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

[[nodiscard]] ColliderShape BuildMeshColliderShape(
    JoltSimulationState& Sim,
    const ColliderComponent& Collider,
    const core::Vec3& AbsoluteScale,
    BodyMotionKind MotionKind,
    const SurfacePhysicsMaterial* MaterialPtr
) {
    ColliderMeshGeometry Geometry;
    if (!LoadColliderMeshGeometry(Sim, Collider.MeshAssetPath.GetPath(), Geometry)) {
        WarnColliderOnce(Sim, Collider.MeshAssetPath.GetPath(), "could not be loaded; using a box collider");
        return ColliderShape{.Mesh = std::move(Geometry.Lease)};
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
            return ColliderShape{.Mesh = std::move(Geometry.Lease)};
        }
        return ColliderShape{.Shape = Result.Get(), .Mesh = std::move(Geometry.Lease)};
    }

    JPH::Array<JPH::Vec3> HullPoints;
    HullPoints.reserve(Geometry.Positions.size());
    for (const core::Vec3& Position : Geometry.Positions) {
        HullPoints.push_back(ToJoltVec3(Position * AbsoluteScale));
    }
    JPH::ConvexHullShapeSettings HullSettings(HullPoints, 0.02f, MaterialPtr);
    auto Result = HullSettings.Create();
    if (!Result.IsValid()) {
        WarnColliderOnce(
            Sim,
            Collider.MeshAssetPath.GetPath(),
            std::format("failed as a convex hull ({}); using a box collider", Result.GetError().c_str())
        );
        return ColliderShape{.Mesh = std::move(Geometry.Lease)};
    }
    return ColliderShape{.Shape = Result.Get(), .Mesh = std::move(Geometry.Lease)};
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
        Collider.MeshAssetPath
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
    const auto RawSurfIndex = static_cast<usize>(Collider.Surface);
    const usize SurfIndex =
        (RawSurfIndex < Sim.JoltMaterials.size()) ? RawSurfIndex : static_cast<usize>(SurfaceType::Default);
    const SurfacePhysicsMaterial* MaterialPtr = Sim.JoltMaterials[SurfIndex].GetPtr();

    ColliderShape Built;

    switch (Collider.Shape) {
        case ColliderShapeKind::Sphere: {
            const f32 Radius = std::max(0.01f, Collider.RadiusM * MaxScale);
            JPH::SphereShapeSettings Settings(Radius, MaterialPtr);
            auto Result = Settings.Create();
            if (Result.IsValid()) {
                Built.Shape = Result.Get();
            }
            break;
        }
        case ColliderShapeKind::Capsule: {
            const f32 Radius = std::max(0.01f, Collider.RadiusM * MaxXzScale);
            const f32 HalfHeight = std::max(0.005f, Collider.HalfHeightM * AbsoluteScale.y);
            JPH::CapsuleShapeSettings Settings(HalfHeight, Radius, MaterialPtr);
            auto Result = Settings.Create();
            if (Result.IsValid()) {
                Built.Shape = Result.Get();
            }
            break;
        }
        case ColliderShapeKind::Cylinder: {
            const f32 Radius = std::max(0.01f, Collider.RadiusM * MaxXzScale);
            const f32 HalfHeight = std::max(0.01f, Collider.HalfHeightM * AbsoluteScale.y);
            const f32 ConvexRadius = std::min(0.05f, std::min(Radius, HalfHeight) * 0.45f);
            JPH::CylinderShapeSettings Settings(HalfHeight, Radius, ConvexRadius, MaterialPtr);
            auto Result = Settings.Create();
            if (Result.IsValid()) {
                Built.Shape = Result.Get();
            }
            break;
        }
        case ColliderShapeKind::ConvexHull:
        case ColliderShapeKind::StaticTriangleMesh: {
            Built = BuildMeshColliderShape(Sim, Collider, AbsoluteScale, MotionKind, MaterialPtr);
            break;
        }
        case ColliderShapeKind::Box:
            break;
    }

    if (Built.Shape == nullptr) {
        const core::Vec3 ScaledHalf = glm::max(glm::abs(Collider.HalfExtentsM) * AbsoluteScale, core::Vec3{0.01f});
        const f32 MinAxis = std::min({ScaledHalf.x, ScaledHalf.y, ScaledHalf.z});
        const f32 ConvexRadius = std::min(0.05f, MinAxis * 0.45f);
        JPH::BoxShapeSettings BoxSettings(ToJoltVec3(ScaledHalf), ConvexRadius, MaterialPtr);
        auto Result = BoxSettings.Create();
        PLANA_VERIFY(Result.IsValid(), "Failed to create fallback Jolt BoxShape");
        Built.Shape = Result.Get();
    }

    if (Collider.LocalOffsetM != core::Vec3{0.0f} || Collider.LocalRotation != core::Quat{1.0f, 0.0f, 0.0f, 0.0f}) {
        const core::Vec3 ScaledOffset = Collider.LocalOffsetM * AbsoluteScale;
        JPH::RotatedTranslatedShapeSettings OffsetSettings(
            ToJoltVec3(ScaledOffset),
            ToJoltQuat(Collider.LocalRotation),
            Built.Shape
        );
        auto OffsetResult = OffsetSettings.Create();
        if (OffsetResult.IsValid()) {
            Built.Shape = OffsetResult.Get();
        }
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
    if (RigidBody.MotionKind == BodyMotionKind::Dynamic) {
        Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        Settings.mMassPropertiesOverride.mMass = RigidBody.MassKg;
    }
    return Settings;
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
        if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
            auto Transform = *CurrentTransform;
            Transform.Position = Request.Position;
            Transform.Rotation = Rotation;
            Transform.MarkTeleported();
            TargetWorld.Set(Entity, Transform);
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

void WakeBodiesTouching(JoltSimulationState& Sim, JPH::BodyID BodyId) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    JPH::AABox Bounds = BodyInterface.GetTransformedShape(BodyId).GetWorldSpaceBounds();
    Bounds.ExpandBy(JPH::Vec3::sReplicate(Sim.JoltSystem.GetPhysicsSettings().mSpeculativeContactDistance));
    BodyInterface.ActivateBodiesInAABox(Bounds, JPH::BroadPhaseLayerFilter{}, JPH::ObjectLayerFilter{});
}

void DestroyStandaloneBody(PhysicsWorld::ImplState& State, world::EntityId Entity) {
    JoltSimulationState& Sim = *State.Sim;
    const auto Found = Sim.BodiesByEntity.find(Entity);
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    WakeBodiesTouching(Sim, Found->second.BodyId);
    BodyInterface.RemoveBody(Found->second.BodyId);
    BodyInterface.DestroyBody(Found->second.BodyId);
    Sim.BodiesByEntity.erase(Found);
}

[[nodiscard]] bool CreateStandaloneBody(
    PhysicsWorld::ImplState& State,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider,
    const AppliedBodySettings& Applied,
    core::StringId Layer,
    u8 LayerIndex,
    bool IsSensor,
    const core::Vec3& StartLinearVelocityMps,
    const core::Vec3& StartAngularVelocityRadPerSec
) {
    JoltSimulationState& Sim = *State.Sim;
    const auto& RigidBody = Applied.Body;
    ColliderShape Built = BuildJoltShape(Sim, Collider, Transform.Scale, RigidBody.MotionKind);
    JPH::BodyCreationSettings Settings = MakeStandaloneBodySettings(
        Built.Shape,
        Entity,
        Transform.Position,
        Transform.Rotation,
        Applied,
        LayerIndex,
        IsSensor
    );
    if (RigidBody.MotionKind == BodyMotionKind::Dynamic) {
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
            .IsSensor = IsSensor,
            .Owner = BodyOwnerKind::StandaloneCollider,
            .ShapeMesh = std::move(Built.Mesh),
            .LastCollider = Collider,
            .LastSettings = Applied,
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

void UpdateBodySettings(JoltSimulationState& Sim, TrackedBodyRecord& Record, const AppliedBodySettings& Applied) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    BodyInterface.SetFriction(Record.BodyId, Applied.Friction);
    BodyInterface.SetRestitution(Record.BodyId, Applied.Restitution);
    if (Record.LastSettings.Body.GravityFactor != Applied.Body.GravityFactor) {
        BodyInterface.SetGravityFactor(Record.BodyId, Applied.Body.GravityFactor);
        BodyInterface.ActivateBody(Record.BodyId);
    }
    BodyInterface.SetMotionQuality(
        Record.BodyId,
        Applied.Body.ContinuousCollisionDetection ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete
    );
    if (Record.MotionKind == BodyMotionKind::Dynamic) {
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
    Record.LastSettings = Applied;
}

void FollowTransform(
    JoltSimulationState& Sim,
    TrackedBodyRecord& Record,
    BodyMotionKind MotionKind,
    const world::TransformComponent& Transform,
    f32 FixedDeltaSec
) {
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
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
            WakeBodiesTouching(Sim, Record.BodyId);
            BodyInterface.SetPositionAndRotation(
                Record.BodyId,
                ToJoltRVec3(Transform.Position),
                ToJoltQuat(Transform.Rotation),
                JPH::EActivation::DontActivate
            );
            WakeBodiesTouching(Sim, Record.BodyId);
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

bool SyncStandaloneCollider(
    PhysicsWorld::ImplState& State,
    PhysicsSourceWorld TargetWorld,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider,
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

    AppliedBodySettings Applied;
    if (RigidBodyPtr != nullptr) {
        Applied.Body = *RigidBodyPtr;
        if (const auto* Locked = TargetWorld.TryGet<LockedAxesComponent>(Entity)) {
            Applied.Locked = *Locked;
        }
        if (BuildAllowedDofs(Applied.Locked) == JPH::EAllowedDOFs::None) {
            Applied.Body.MotionKind = BodyMotionKind::Static;
        }
    } else {
        Applied.Body.MotionKind = BodyMotionKind::Static;
    }
    const core::StringId EffectiveLayer = Collider.Layer.IsEmpty() ? DefaultPhysicsLayer : Collider.Layer;
    const u8 EffectiveLayerIndex = State.ResolveLayerIndex(EffectiveLayer);

    const SurfaceMaterialParams& SurfParams = State.Surfaces.Get(Collider.Surface);
    Applied.Friction = Collider.OverrideFriction >= 0.0f ? Collider.OverrideFriction : SurfParams.Friction;
    Applied.Restitution = Collider.OverrideRestitution >= 0.0f ? Collider.OverrideRestitution : SurfParams.Restitution;

    if (ExistingIt != Sim.BodiesByEntity.end() &&
        (ExistingIt->second.MotionKind != Applied.Body.MotionKind || ExistingIt->second.IsSensor != IsSensor ||
         ExistingIt->second.Layer != EffectiveLayer || ExistingIt->second.LayerIndex != EffectiveLayerIndex)) {
        DestroyStandaloneBody(State, Entity);
        ExistingIt = Sim.BodiesByEntity.end();
    }
    if (ExistingIt == Sim.BodiesByEntity.end()) {
        auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity);
        const bool Resumes = BodyRun != nullptr && BodyRun->HasBody;
        const core::Vec3 StartLinearVelocityMps =
            Resumes ? BodyRun->LinearVelocityMps : Applied.Body.InitialLinearVelocityMps;
        const core::Vec3 StartAngularVelocityRadPerSec =
            Resumes ? BodyRun->AngularVelocityRadPerSec : Applied.Body.InitialAngularVelocityRadPerSec;
        if (BodyRun != nullptr) {
            BodyRun->HasBody = true;
        }
        return CreateStandaloneBody(
            State,
            Entity,
            Transform,
            Collider,
            Applied,
            EffectiveLayer,
            EffectiveLayerIndex,
            IsSensor,
            StartLinearVelocityMps,
            StartAngularVelocityRadPerSec
        );
    }

    TrackedBodyRecord& Record = ExistingIt->second;

    const bool MeshSwapped = Record.ShapeMesh.IsValid() &&
        Sim.Assets->GetMeshState(Record.ShapeMesh.Get()) == asset::AssetLoadState::Unloaded;
    const bool ShapeChanged =
        MeshSwapped || Record.LastScale != Transform.Scale || ShapeInputs(Record.LastCollider) != ShapeInputs(Collider);
    if (ShapeChanged) {
        ColliderShape Built = BuildJoltShape(Sim, Collider, Transform.Scale, Applied.Body.MotionKind);
        WakeBodiesTouching(Sim, Record.BodyId);
        BodyInterface.SetShape(Record.BodyId, Built.Shape, false, JPH::EActivation::Activate);
        WakeBodiesTouching(Sim, Record.BodyId);
        Record.ShapeMesh = std::move(Built.Mesh);
        Record.LastCollider = Collider;
        Record.LastScale = Transform.Scale;
        Record.Surface = Collider.Surface;
    }

    if (ShapeChanged || Record.LastSettings != Applied) {
        UpdateBodySettings(Sim, Record, Applied);
    }
    FollowTransform(Sim, Record, Applied.Body.MotionKind, Transform, FixedDeltaSec);
    return false;
}

}  // namespace

void PhysicsWorld::SyncFromWorld(PhysicsSourceWorld TargetWorld, f32 FixedDeltaSec) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncFromWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    Sim.TickDeltaSec = FixedDeltaSec;

    ApplyStartedRagdolls(Sim, TargetWorld);
    RefreshPhysicsLayers(*Impl, TargetWorld);
    SyncCharactersFromWorld(Sim, TargetWorld);
    SyncRagdollsFromWorld(*this, Sim, TargetWorld, FixedDeltaSec);

    Impl->Surfaces = TargetWorld.GetResource<SurfaceMaterialsTuningParams>();
    Impl->SurfacesRevision = TargetWorld.GetResourceRevision<SurfaceMaterialsTuningParams>();

    DestroyStaleStandaloneBodies(*Impl, TargetWorld);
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

    ApplyTeleportAndVelocityRequests(Sim, TargetWorld, !(FixedDeltaSec > 0.0f));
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

}  // namespace

namespace {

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
    ++Sim.StepsExecuted;
}

void PhysicsWorld::SyncToWorld(PhysicsResultWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncToWorld");
    if (!IsInitialized()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;

    SyncCharactersToWorld(Sim, TargetWorld);
    SyncRagdollsToWorld(*this, Sim, TargetWorld, Sim.TickDeltaSec);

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
            if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
                auto Transform = *CurrentTransform;
                Transform.Position = NewPosition;
                Transform.Rotation = NewRotation;
                TargetWorld.Set(Entity, Transform);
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

}  // namespace plana::physics
