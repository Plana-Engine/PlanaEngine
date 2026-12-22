#include "plana/physics/PhysicsWorld.h"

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
    JPH::ContactSettings&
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
