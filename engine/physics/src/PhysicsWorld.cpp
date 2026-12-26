#include "plana/physics/PhysicsWorld.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>

#include "JoltGlobalTypes.h"
#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/world/Components.h"

namespace plana::physics {

namespace {

std::mutex GlobalJoltInitializeMutex;
u32 GlobalJoltRefCount = 0;

}  // namespace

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

void RemoveBody(JoltSimulationState& Sim, const TrackedBodyRecord& Record) {
    JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterface();
    Bodies.RemoveBody(Record.BodyId);
    Bodies.DestroyBody(Record.BodyId);
}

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

    const auto SortKey = [](const CollisionMessage& Contact) {
        const core::WorldPosition64& Point = Contact.ContactPoint;
        return std::tuple(
            Contact.EntityA.Entity,
            Contact.EntityB.Entity,
            -Contact.NormalImpulseNs,
            -Contact.RelativeSpeedMps,
            Contact.SurfaceA,
            Contact.SurfaceB,
            std::tie(Point.X, Point.Y, Point.Z)
        );
    };
    std::ranges::sort(Drained, std::ranges::less{}, SortKey);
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
        .AToBNormal = Normal,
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
        return Found->second.LastCollider.Surface;
    }
    return SurfaceType::Default;
}

JPH::BodyID JoltSimulationState::FindBodyId(world::EntityId Entity) const noexcept {
    const auto Found = BodiesByEntity.find(Entity);
    return Found != BodiesByEntity.end() ? Found->second.BodyId : JPH::BodyID{};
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
        if (LayerParams.IsWall) {
            Out.WallMask |= (1u << *IndexA);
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

std::optional<u8> PhysicsWorld::ImplState::FindLayerOrWarn(core::StringId Layer, std::string_view Consequence) const {
    const core::StringId Effective = Layer.IsEmpty() ? DefaultPhysicsLayer : Layer;
    const std::optional<u8> Found = CompiledLayers.FindIndex(Effective);
    if (!Found) {
        std::scoped_lock Lock(WarnedLayersMutex);
        if (WarnedUnknownLayers.insert(Effective).second) {
            PLANA_LOG_WARN("Unknown physics layer '{}'{}", Effective.GetText(), Consequence);
        }
    }
    return Found;
}

u8 PhysicsWorld::ImplState::ResolveLayerIndex(core::StringId Layer) const {
    return FindLayerOrWarn(Layer, "; falling back to 'default'").value_or(CompiledPhysicsLayers::DefaultIndex);
}

u32 PhysicsWorld::ImplState::ResolveLayerBit(core::StringId Layer) const {
    const std::optional<u8> Index = FindLayerOrWarn(Layer, " in query mask; ignoring it");
    return Index ? 1u << *Index : 0u;
}

PhysicsWorld::PhysicsWorld()
    : Impl(std::make_unique<ImplState>(PhysicsWorldConfig{})) {}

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
    TargetWorld.RegisterRequest<CharacterLaunchRequest>();
    TargetWorld.RegisterRequest<CharacterRootMotionRequest>();
    TargetWorld.RegisterRequest<CharacterAnimationTurnRequest>();
    TargetWorld.RegisterRequest<RagdollActivateRequest>();
    TargetWorld.RegisterRequest<RagdollRecoverRequest>();
    TargetWorld.RegisterRequest<BodyImpulseRequest>();
    TargetWorld.RegisterRequest<BodyBuoyancyRequest>();
    TargetWorld.RegisterRequest<TeleportRequest>();
    TargetWorld.RegisterRequest<SetBodyVelocityRequest>();
    TargetWorld.RegisterComponent<SensorComponent>();
    TargetWorld.RegisterComponent<SensorRuntimeComponent>();
    TargetWorld.RegisterMessage<CollisionMessage>();
    TargetWorld.RegisterMessage<SensorEnteredMessage>();
    TargetWorld.RegisterMessage<SensorExitedMessage>();
}

void PhysicsWorld::CreateSimulationState(core::JobPool& InJobPool, asset::AssetManager* InAssetManager) {
    auto NewSim = std::make_unique<JoltSimulationState>(&Impl->CompiledLayers);
    NewSim->Jobs = &InJobPool;
    NewSim->Assets = InAssetManager;

    for (u8 SurfIndex = 0; SurfIndex < static_cast<u8>(SurfaceType::Count); ++SurfIndex) {
        NewSim->JoltMaterials[SurfIndex] = new SurfacePhysicsMaterial(static_cast<SurfaceType>(SurfIndex));
    }
    const JPH::EmptyShapeSettings EmptySettings;
    auto EmptyResult = EmptySettings.Create();
    PLANA_VERIFY(EmptyResult.IsValid(), "Failed to create Jolt EmptyShape");
    NewSim->EmptyCharacterShape = EmptyResult.Get();

    // How much a step needs follows from the bodies and contacts of that step. A busy step allocates the rest.
    constexpr u32 PreallocatedStepBytes = 16u * 1024u * 1024u;
    NewSim->TempAllocator = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(PreallocatedStepBytes);
    NewSim->JobAdapter.Initialize(InJobPool);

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
    Settings.mNumVelocitySteps = std::max(2u, Impl->Config.SolverVelocityIterations);
    Settings.mNumPositionSteps = std::max(1u, Impl->Config.SolverPositionIterations);
    NewSim->JoltSystem.SetPhysicsSettings(Settings);
    NewSim->JoltSystem.SetGravity(ToJoltVec3(Impl->Config.Gravity));
    NewSim->JoltSystem.SetContactListener(&NewSim->ContactCollector);

    Impl->Sim = std::move(NewSim);
}

void PhysicsWorld::Initialize(
    core::JobPool& InJobPool,
    asset::AssetManager* InAssetManager,
    const PhysicsWorldConfig& InConfig
) {
    if (Impl->Sim != nullptr) {
        return;
    }

    AcquireJoltGlobalTypes();

    Impl = std::make_unique<ImplState>(InConfig);
    CreateSimulationState(InJobPool, InAssetManager);
    PLANA_LOG_INFO("Initialized Jolt PhysicsWorld (max_bodies={})", Impl->Config.MaxBodies);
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

    core::JobPool* const Jobs = Impl->Sim->Jobs;
    asset::AssetManager* const Assets = Impl->Sim->Assets;
    Impl->Sim->JobAdapter.Shutdown();
    Impl->Sim.reset();
    CreateSimulationState(*Jobs, Assets);
}

void PhysicsWorld::DestroyAllBodies() {
    JoltSimulationState& Sim = *Impl->Sim;

    DestroyAllTrackedRagdolls(Sim);
    DestroyAllTrackedCharacters(Sim);

    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (Record.Owner == BodyOwnerKind::StandaloneCollider) {
            RemoveBody(Sim, Record);
        }
    }
    Sim.BodiesByEntity.clear();
    Sim.ContactCollector.ClearPending();
    Sim.Carried.LastContacts.clear();
}

void PhysicsWorld::AddImpulse(world::EntityId Entity, const core::Vec3& ImpulseNs) {
    if (!IsInitialized() || !Entity.IsValid()) {
        return;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    if (const auto Ragdoll = Sim.RagdollsByEntity.find(Entity); Ragdoll != Sim.RagdollsByEntity.end()) {
        Ragdoll->second->RagdollInstance->AddImpulse(ToJoltVec3(ImpulseNs / static_cast<f32>(RagdollLimbCount)));
        return;
    }
    const JPH::BodyID BodyId = Sim.FindBodyId(Entity);
    JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterface();
    if (BodyId.IsInvalid() || Bodies.GetMotionType(BodyId) != JPH::EMotionType::Dynamic) {
        PLANA_LOG_WARN(
            "An impulse on entity {} does nothing: it is neither a dynamic body nor an active ragdoll",
            Entity.Pack64()
        );
        return;
    }
    Bodies.AddImpulse(BodyId, ToJoltVec3(ImpulseNs));
}

core::Vec3 PhysicsWorld::GetLinearVelocity(world::EntityId Entity) const {
    const JPH::BodyID BodyId = IsInitialized() ? Impl->Sim->FindBodyId(Entity) : JPH::BodyID{};
    return BodyId.IsInvalid() ? core::Vec3{0.0f}
                              : FromJoltVec3(Impl->Sim->JoltSystem.GetBodyInterface().GetLinearVelocity(BodyId));
}

bool PhysicsWorld::IsBodyActive(world::EntityId Entity) const {
    const JPH::BodyID BodyId = IsInitialized() ? Impl->Sim->FindBodyId(Entity) : JPH::BodyID{};
    return !BodyId.IsInvalid() && Impl->Sim->JoltSystem.GetBodyInterface().IsActive(BodyId);
}

void PhysicsWorld::FindBodyBounds(world::EntityId Entity, std::vector<BodyBounds>& Out) const {
    Out.clear();
    if (!IsInitialized()) {
        return;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const auto Add = [&](JPH::BodyID BodyId) {
        const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), BodyId);
        if (!Lock.Succeeded()) {
            return;
        }
        const JPH::AABox& Bounds = Lock.GetBody().GetWorldSpaceBounds();
        Out.push_back({
            .Center = FromJoltRVec3(JPH::RVec3(Bounds.GetCenter())),
            .HalfExtentsM = FromJoltVec3(Bounds.GetExtent()),
            .LinearVelocityMps = FromJoltVec3(Lock.GetBody().GetLinearVelocity()),
        });
    };
    if (const auto Ragdoll = Sim.RagdollsByEntity.find(Entity); Ragdoll != Sim.RagdollsByEntity.end()) {
        std::ranges::for_each(Ragdoll->second->RagdollInstance->GetBodyIDs(), Add);
    } else {
        Add(Sim.FindBodyId(Entity));
    }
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

core::Json PhysicsWorld::Inspect(const world::World& TargetWorld) const {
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
        {"gravity", {Impl->Config.Gravity.x, Impl->Config.Gravity.y, Impl->Config.Gravity.z}},
        {"max_bodies", Impl->Config.MaxBodies},
        {"max_contacts", Impl->Config.MaxContactConstraints},
        {"steps_executed", Sim.Carried.StepsExecuted},
        {"last_step_ms", Sim.LastStepDurationMs},
        {"total_bodies", GetTotalBodyCount()},
        {"active_bodies", GetActiveBodyCount()},
        {"tracked_entities", Sim.BodiesByEntity.size()},
        {"tracked_characters", Sim.CharactersByEntity.size()},
        {"tracked_ragdolls", Sim.RagdollsByEntity.size()},
        {"characters", InspectCharacters(Sim, TargetWorld)},
        {"ragdolls", InspectRagdolls(Sim, TargetWorld)},
        {"last_step_contacts", Sim.Carried.LastContacts.size()},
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
        const JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
        const core::Vec3 LinearVelocity = FromJoltVec3(BodyInterface.GetLinearVelocity(Record.BodyId));
        const core::Vec3 AngularVelocity = FromJoltVec3(BodyInterface.GetAngularVelocity(Record.BodyId));
        Out["rigid_body"] = {
            {"jolt_body_id", Record.BodyId.GetIndexAndSequenceNumber()},
            {"active", BodyInterface.IsActive(Record.BodyId)},
            {"layer", std::string(Record.Layer.GetText())},
            {"surface", std::string(core::EnumName(Record.LastCollider.Surface))},
            {"linear_velocity", {LinearVelocity.x, LinearVelocity.y, LinearVelocity.z}},
            {"angular_velocity", {AngularVelocity.x, AngularVelocity.y, AngularVelocity.z}},
        };
    }

    const auto* CharacterRun = TargetWorld.TryGet<CharacterControllerRuntimeComponent>(Entity);
    if (const auto CharacterIt = Sim.CharactersByEntity.find(Entity);
        CharacterIt != Sim.CharactersByEntity.end() && CharacterRun != nullptr) {
        Out["character"] = {
            {"state", core::EnumName(CharacterRun->State)},
            {"grounded", CharacterRun->IsGrounded},
            {"applied_crouch_shape", CharacterIt->second->AppliedCrouchShape},
        };
    }

    if (const auto RagdollIt = Sim.RagdollsByEntity.find(Entity); RagdollIt != Sim.RagdollsByEntity.end()) {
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
            {"active_physics", true},
            {"group_id", RagdollRecord.GroupId},
            {"limbs", std::move(LimbsArray)},
        };
    } else if (TargetWorld.Has<RagdollComponent>(Entity)) {
        const auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(Entity);
        Out["ragdoll"] = {
            {"active_physics", false},
            {"state", core::EnumName(RagdollRun != nullptr ? RagdollRun->State : RagdollState::Inactive)},
            {"recovery_timer_sec", RagdollRun != nullptr ? RagdollRun->RecoveryElapsedSec : 0.0f},
        };
    }

    return Out;
}

}  // namespace plana::physics
