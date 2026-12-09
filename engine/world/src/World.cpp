#include "plana/world/World.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <set>
#include <span>
#include <unordered_set>
#include <utility>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/TimelineComponent.h"

namespace plana::world {

World::World(u64 InDeterministicSeed)
    : DeterministicSeed(InDeterministicSeed) {
    // Reserve built-in engine components in deterministic registration order.
    RegisterComponent<NameComponent>();
    RegisterComponent<TagComponent>();
    RegisterComponent<TransformComponent>();
    RegisterComponent<GlobalTransformComponent>();
    RegisterComponent<RenderInterpolationComponent>();
    RegisterComponent<RenderInterpolationRuntimeComponent>();
    RegisterComponent<ChildOfComponent>();
    RegisterComponent<BoneSocketComponent>();
    RegisterComponent<BoneSocketRuntimeComponent>();
    RegisterComponent<MeshComponent>();
    RegisterComponent<MaterialOverrideComponent>();
    RegisterComponent<DebugWireBoxComponent>();
    RegisterComponent<VisibilityComponent>();
    RegisterComponent<GlobalVisibilityComponent>();
    RegisterComponent<EnvironmentComponent>();
    RegisterComponent<CameraComponent>();
    RegisterComponent<ProjectionComponent>();
    RegisterComponent<ExposureComponent>();
    RegisterComponent<DepthOfFieldComponent>();
    RegisterComponent<DepthOfFieldRuntimeComponent>();
    RegisterComponent<FreeFlyCameraComponent>();
    RegisterComponent<DirectionalLightComponent>();
    RegisterComponent<KinematicMotionComponent>();
    RegisterComponent<PointLightComponent>();
    RegisterComponent<SpotLightComponent>();
    RegisterComponent<TimelineComponent>();
    RegisterComponent<TimelineRuntimeComponent>();
    RegisterComponent<ParticleEffectComponent>();
    RegisterComponent<ReflectionProbeComponent>();
    RegisterComponent<PrefabComponent>();
    RegisterRequest<ParticlePlayRequest>();
    RegisterRequest<ParticleBurstRequest>();
    RegisterRequest<TimelineSeekRequest>();
}

World::~World() noexcept = default;

void World::SetDeterministicSeed(u64 InSeed) noexcept {
    DeterministicSeed = InSeed;
}

EntityId World::Spawn(std::string_view Name) {
    return SpawnUnchecked(Name, TakeSeededUuid());
}

core::Uuid World::TakeSeededUuid() {
    // Namespace 0 leaves the seed untouched, so single-player Uuids do not depend on the namespace feature.
    const u64 Seed = DeterministicSeed ^ (static_cast<u64>(UuidNamespace) * 0x9E3779B97F4A7C15ULL);
    core::Uuid AssignedUuid{};
    do {
        ++NextUuidCounter;
        AssignedUuid = core::Uuid::FromSeed(Seed, NextUuidCounter);
    } while (UuidToEntity.contains(AssignedUuid));
    return AssignedUuid;
}

EntityId World::SpawnWithUuid(std::string_view Name, core::Uuid Id) {
    if (!Id.IsValid() || UuidToEntity.contains(Id)) {
        return EntityId{};
    }
    return SpawnUnchecked(Name, Id);
}

EntityId World::SpawnUnchecked(std::string_view Name, core::Uuid AssignedUuid) {
    if (AccessRecorder != nullptr) {
        AccessRecorder->RecordStructuralChange();
    }

    u32 SlotIndex = 0;
    if (!FreeIndices.empty()) {
        // Pop smallest recycled index so entity allocation remains deterministic.
        const auto MinIterator = std::ranges::min_element(FreeIndices);
        SlotIndex = *MinIterator;
        FreeIndices.erase(MinIterator);
    } else {
        SlotIndex = static_cast<u32>(Slots.size());
        Slots.push_back(EntitySlot{});
    }

    EntitySlot& Slot = Slots[SlotIndex];
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Slot.Alive = true;
    Slot.Id = AssignedUuid;
    ++AliveCount;

    const EntityId Handle{SlotIndex, Slot.Generation};
    UuidToEntity[AssignedUuid] = Handle;

    if (!Name.empty()) {
        NameComponent InitialName{};
        InitialName.Name = std::string(Name);
        AddOrReplace<NameComponent>(Handle, std::move(InitialName));
    }

    return Handle;
}

bool World::Despawn(EntityId Entity) {
    PLANA_ASSERT(
        IterationLockDepth == 0,
        "Despawn cannot be called during World::Each; call "
        "GetCommands().Despawn() instead"
    );
    if (!IsAlive(Entity)) {
        return false;
    }
    std::vector<EntityId> Subtree{Entity};
    AppendDescendants(Subtree);
    for (const EntityId Member : Subtree) {
        // A destroy hook may already have removed a later member.
        if (IsAlive(Member)) {
            DespawnSingle(Member);
        }
    }
    return true;
}

std::vector<EntityId> World::CollectWithDescendants(EntityId Entity) const {
    if (!IsAlive(Entity)) {
        return {};
    }
    std::vector<EntityId> Subtree{Entity};
    AppendDescendants(Subtree);
    return Subtree;
}

void World::AppendDescendants(std::vector<EntityId>& Entities) const {
    const auto* ChildOfPool = FindPool<ChildOfComponent>();
    if (ChildOfPool == nullptr || Entities.empty()) {
        return;
    }
    std::unordered_set<core::Uuid, core::UuidHasher> Included;
    Included.reserve(Entities.size());
    for (const EntityId Entity : Entities) {
        Included.insert(GetUuid(Entity));
    }
    // Only entities that have a parent are scanned.
    const std::span<const EntityId> DenseEntities = ChildOfPool->GetDenseEntities();
    const std::span<const ChildOfComponent> DenseParents = ChildOfPool->GetDenseComponents();
    // One scan per hierarchy level; a cycle ends because an included entity is never added again.
    std::vector<EntityId> Level;
    while (true) {
        Level.clear();
        for (usize Index = 0; Index < DenseEntities.size(); ++Index) {
            const core::Uuid& ParentUuid = DenseParents[Index].Parent.Id;
            if (ParentUuid.IsValid() && Included.contains(ParentUuid) &&
                !Included.contains(GetUuid(DenseEntities[Index]))) {
                Level.push_back(DenseEntities[Index]);
            }
        }
        if (Level.empty()) {
            return;
        }
        std::ranges::sort(Level);
        for (const EntityId Child : Level) {
            Included.insert(GetUuid(Child));
            Entities.push_back(Child);
        }
    }
}

void World::DespawnSingle(EntityId Entity) {
    if (AccessRecorder != nullptr) {
        AccessRecorder->RecordStructuralChange();
    }

    EntitySlot& Slot = Slots[Entity.Index];
    const core::Uuid OldUuid = Slot.Id;

    for (auto& Pool : Pools) {
        (void)Pool->Remove(Entity);
    }

    UuidToEntity.erase(OldUuid);
    Slot.Alive = false;
    Slot.Id = core::Uuid{};
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }

    FreeIndices.push_back(Entity.Index);
    --AliveCount;
}

void World::Clear() {
    PLANA_ASSERT(IterationLockDepth == 0, "World::Clear() cannot be called during World::Each");
    for (auto& Pool : Pools) {
        Pool->Clear();
    }

    // Preserve slot generations across Clear() so stale EntityId handles never alias new entities.
    FreeIndices.clear();
    FreeIndices.reserve(Slots.size());
    for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
        EntitySlot& Slot = Slots[Index];
        if (Slot.Alive) {
            Slot.Alive = false;
            Slot.Id = core::Uuid{};
            ++Slot.Generation;
            if (Slot.Generation == 0) {
                Slot.Generation = 1;
            }
        }
        FreeIndices.push_back(Index);
    }

    UuidToEntity.clear();
    PendingCommands.PendingPrefabSpawns.clear();
    PendingCommands.PendingDespawns.clear();
    for (auto& [Type, Queue] : RequestQueues) {
        Queue->Clear();
    }
    ClearMessages();
    for (const GameResourceSlot& Slot : GameResources) {
        Slot.Reset(*this);
    }
    DebugDraws.Clear();
    AliveCount = 0;
    NextUuidCounter = 0;
}

bool World::SendRequestJson(std::string_view TypeName, const core::Json& Fields, std::string& OutError) {
    const auto Found = RequestQueuesByName.find(std::string(TypeName));
    if (Found == RequestQueuesByName.end()) {
        OutError = std::format("Unknown request type '{}'", TypeName);
        return false;
    }
    return Found->second->PushJson(Fields, OutError);
}

std::vector<const core::TypeDescriptor*> World::GetRequestTypes() const {
    std::vector<const core::TypeDescriptor*> Types;
    Types.reserve(RequestQueuesByName.size());
    for (const auto& [Name, Queue] : RequestQueuesByName) {
        Types.push_back(Queue->Descriptor);
    }
    std::ranges::sort(Types, {}, &core::TypeDescriptor::Name);
    return Types;
}

void World::ClearMessages() noexcept {
    for (auto& [Type, Queue] : MessageQueues) {
        Queue->Clear();
    }
}

std::vector<World::UntakenRequests> World::EndRequestTick() {
    std::vector<UntakenRequests> Dropped;
    for (const auto& [Name, Queue] : RequestQueuesByName) {
        if (Queue->CarriedCount > 0) {
            Dropped.push_back(UntakenRequests{.TypeName = Name, .Count = Queue->CarriedCount});
            Queue->DropOldest(Queue->CarriedCount);
        }
        Queue->CarriedCount = Queue->Size();
    }
    std::ranges::sort(Dropped, {}, &UntakenRequests::TypeName);
    return Dropped;
}

bool World::IsAlive(EntityId Entity) const noexcept {
    if (!Entity.IsValid() || Entity.Index >= Slots.size()) {
        return false;
    }
    const EntitySlot& Slot = Slots[Entity.Index];
    return Slot.Alive && Slot.Generation == Entity.Generation;
}

core::Uuid World::GetUuid(EntityId Entity) const noexcept {
    if (!IsAlive(Entity)) {
        return core::Uuid{};
    }
    return Slots[Entity.Index].Id;
}

EntityId World::FindEntityByUuid(const core::Uuid& Id) const noexcept {
    if (!Id.IsValid()) {
        return EntityId{};
    }
    const auto Found = UuidToEntity.find(Id);
    if (Found == UuidToEntity.end() || !IsAlive(Found->second)) {
        return EntityId{};
    }
    return Found->second;
}

EntityRef World::MakeRef(EntityId Entity) const noexcept {
    if (!IsAlive(Entity)) {
        return EntityRef{};
    }
    return EntityRef{.Id = Slots[Entity.Index].Id, .Entity = Entity};
}

EntityId World::Resolve(const EntityRef& Ref) const noexcept {
    if (!Ref.Id.IsValid()) {
        return EntityId{};
    }
    if (IsAlive(Ref.Entity) && Slots[Ref.Entity.Index].Id == Ref.Id) {
        return Ref.Entity;
    }
    return FindEntityByUuid(Ref.Id);
}

EntityId World::Resolve(EntityRef& Ref) const noexcept {
    Ref.Entity = Resolve(std::as_const(Ref));
    return Ref.Entity;
}

EntityId World::FindEntityByName(std::string_view Name) const noexcept {
    if (Name.empty()) {
        return EntityId{};
    }
    const auto* NamePool = FindPool<NameComponent>();
    if (NamePool == nullptr) {
        return EntityId{};
    }

    EntityId BestMatch{};
    const auto Entities = NamePool->GetDenseEntities();
    const auto Components = NamePool->GetDenseComponents();
    for (usize Index = 0; Index < Entities.size(); ++Index) {
        if (Components[Index].Name == Name && IsAlive(Entities[Index])) {
            if (!BestMatch.IsValid() || Entities[Index] < BestMatch) {
                BestMatch = Entities[Index];
            }
        }
    }
    return BestMatch;
}

std::vector<EntityId> World::GetAliveEntitiesSorted() const {
    std::vector<EntityId> Result;
    Result.reserve(AliveCount);
    for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
        const EntitySlot& Slot = Slots[Index];
        if (Slot.Alive) {
            Result.emplace_back(Index, Slot.Generation);
        }
    }
    return Result;
}

void World::ApplyCommands() {
    PLANA_ASSERT(IterationLockDepth == 0, "World::ApplyCommands() cannot be called during World::Each");
    if (PendingCommands.PendingDespawns.empty() && PendingCommands.PendingPrefabSpawns.empty()) {
        return;
    }
    PLANA_PROFILE_SCOPE("World::ApplyCommands");
    WorldAccessRecorder* const CallerRecorder = AccessRecorder;
    AccessRecorder = nullptr;
    while (!PendingCommands.PendingPrefabSpawns.empty()) {
        std::vector<PendingPrefabSpawn> Spawns;
        Spawns.swap(PendingCommands.PendingPrefabSpawns);
        for (const PendingPrefabSpawn& Spawn : Spawns) {
            std::string Error;
            if (!SpawnPrefabNow(*this, Spawn, Error)) {
                PLANA_LOG_ERROR(World, "Prefab spawn refused, nothing spawned: {}", Error);
            }
        }
    }
    while (!PendingCommands.PendingDespawns.empty()) {
        std::vector<EntityId> Batch;
        Batch.swap(PendingCommands.PendingDespawns);

        std::ranges::sort(Batch);
        const auto UniqueSubrange = std::ranges::unique(Batch);
        Batch.erase(UniqueSubrange.begin(), UniqueSubrange.end());
        std::erase_if(Batch, [this](EntityId Entity) {
            return !IsAlive(Entity);
        });
        // One descendant scan for the whole batch, so many queued despawns stay cheap.
        AppendDescendants(Batch);
        for (const EntityId Entity : Batch) {
            if (IsAlive(Entity)) {
                DespawnSingle(Entity);
            }
        }
    }
    AccessRecorder = CallerRecorder;
}

std::vector<std::string> WorldAccessRecorder::GetTouchedNames() const {
    std::vector<std::string> Names = Named;
    Names.reserve(Named.size() + Typed.size());
    for (const core::TypeDescriptor* Descriptor : Typed) {
        Names.push_back(Descriptor->Name);
    }
    std::ranges::sort(Names);
    const auto Duplicates = std::ranges::unique(Names);
    Names.erase(Duplicates.begin(), Duplicates.end());
    return Names;
}

std::vector<std::string> WorldAccessRecorder::GetWrittenNames() const {
    std::vector<std::string> Names;
    Names.reserve(Written.size());
    for (const core::TypeDescriptor* Descriptor : Written) {
        Names.push_back(Descriptor->Name);
    }
    std::ranges::sort(Names);
    return Names;
}

IComponentPool* World::FindPoolByName(std::string_view ComponentName) noexcept {
    if (AccessRecorder != nullptr) {
        AccessRecorder->RecordName(ComponentName);
    }
    for (auto& Pool : Pools) {
        if (Pool->GetTypeDescriptor().Name == ComponentName) {
            return Pool.get();
        }
    }
    return nullptr;
}

const IComponentPool* World::FindPoolByName(std::string_view ComponentName) const noexcept {
    if (AccessRecorder != nullptr) {
        AccessRecorder->RecordName(ComponentName);
    }
    for (const auto& Pool : Pools) {
        if (Pool->GetTypeDescriptor().Name == ComponentName) {
            return Pool.get();
        }
    }
    return nullptr;
}

std::vector<const core::TypeDescriptor*> World::GetRegisteredComponents() const {
    std::vector<const core::TypeDescriptor*> Result;
    Result.reserve(Pools.size());
    for (const auto& Pool : Pools) {
        Result.push_back(&Pool->GetTypeDescriptor());
    }
    std::ranges::sort(Result, [](const core::TypeDescriptor* Lhs, const core::TypeDescriptor* Rhs) {
        return Lhs->Name < Rhs->Name;
    });
    return Result;
}

void World::CloneRegisteredComponentsTo(World& Target) const {
    if (&Target == this) {
        return;
    }
    for (const auto& Pool : Pools) {
        const std::string& Name = Pool->GetTypeDescriptor().Name;
        const std::type_index TypeKey = Pool->GetTypeIndex();
        if (Target.PoolsByType.contains(TypeKey) || Target.FindPoolByName(Name) != nullptr) {
            continue;
        }
        std::unique_ptr<IComponentPool> Cloned = Pool->CloneEmpty();
        if (!Cloned) {
            continue;
        }
        const usize PoolIndex = Target.Pools.size();
        Target.Pools.push_back(std::move(Cloned));
        Target.PoolsByType.emplace(TypeKey, PoolIndex);
        Target.PoolsByName.emplace(Name, PoolIndex);
    }
}

core::Json World::SerializeEntity(EntityId Entity, core::FieldFlags RequiredFlag) const {
    if (!IsAlive(Entity)) {
        return core::Json{};
    }

    core::Json ComponentsObject = core::Json::MakeObject();
    const auto SortedDescriptors = GetRegisteredComponents();
    for (const core::TypeDescriptor* Description : SortedDescriptors) {
        if (Description->Name == "Name" ||
            (Description->RuntimeOnly && core::HasFieldFlag(RequiredFlag, core::FieldFlags::Serializable))) {
            continue;
        }
        const IComponentPool* Pool = FindPoolByName(Description->Name);
        core::Json ComponentJson;
        if (Pool != nullptr && Pool->SerializeEntityJson(Entity, ComponentJson, RequiredFlag)) {
            ComponentsObject[Description->Name] = std::move(ComponentJson);
        }
    }

    const auto* EntityName = TryGet<NameComponent>(Entity);
    return core::Json{
        {"uuid", Slots[Entity.Index].Id.ToString()},
        {"name", EntityName != nullptr ? EntityName->Name : std::string{}},
        {"components", std::move(ComponentsObject)},
    };
}

bool World::ValidateEntityComponentsJson(
    EntityId Entity,
    const core::Json& ComponentsJson,
    std::string& OutError,
    core::FieldFlags RequiredFlag
) const {
    if (Entity.IsValid() && !IsAlive(Entity)) {
        OutError = "target entity is not alive";
        return false;
    }
    if (!ComponentsJson.IsObject()) {
        OutError = "'components' must be a JSON object";
        return false;
    }

    for (const auto& [ComponentName, ComponentPayload] : ComponentsJson.Members()) {
        const IComponentPool* Pool = FindPoolByName(ComponentName);
        if (Pool == nullptr) {
            OutError = std::format("unknown component type '{}'", ComponentName);
            return false;
        }
        if (Pool->HasWriteOwner()) {
            OutError = std::format(
                "{} is engine state only its module changes; send that module a request instead (world_send_request)",
                ComponentName
            );
            return false;
        }
        if (!Pool->ValidatePatchJson(Entity, ComponentPayload, OutError, RequiredFlag)) {
            return false;
        }
    }
    return true;
}

bool World::ApplyEntityComponentsJson(
    EntityId Entity,
    const core::Json& ComponentsJson,
    std::string& OutError,
    core::FieldFlags RequiredFlag
) {
    if (!IsAlive(Entity)) {
        OutError = "target entity is not alive";
        return false;
    }
    // Phase 1: Validate every component payload before mutating Entity (transactional commit).
    if (!ValidateEntityComponentsJson(Entity, ComponentsJson, OutError, RequiredFlag)) {
        return false;
    }

    // Phase 2: Commit validated components.
    for (const auto& [ComponentName, ComponentPayload] : ComponentsJson.Members()) {
        IComponentPool* Pool = FindPoolByName(ComponentName);
        if (Pool == nullptr || !Pool->PatchOrEmplaceJson(Entity, ComponentPayload, OutError, RequiredFlag)) {
            return false;
        }
    }
    MatchGlobalTransform(Entity);
    return true;
}

bool World::RemoveEntityComponentsByName(
    EntityId Entity,
    const std::vector<std::string>& ComponentNames,
    std::string& OutError
) {
    if (!IsAlive(Entity)) {
        OutError = "target entity is not alive";
        return false;
    }

    std::vector<IComponentPool*> ResolvedPools;
    ResolvedPools.reserve(ComponentNames.size());
    for (const std::string& ComponentName : ComponentNames) {
        IComponentPool* Pool = FindPoolByName(ComponentName);
        if (Pool == nullptr) {
            OutError = std::format("unknown component type '{}'", ComponentName);
            return false;
        }
        if (Pool->HasWriteOwner()) {
            OutError = std::format("{} is engine state only its module adds or removes", ComponentName);
            return false;
        }
        ResolvedPools.push_back(Pool);
    }

    for (IComponentPool* Pool : ResolvedPools) {
        (void)Pool->Remove(Entity);
    }
    MatchGlobalTransform(Entity);
    return true;
}

void World::MatchGlobalTransform(EntityId Entity) {
    const TransformComponent* Transform = TryGet<TransformComponent>(Entity);
    const bool HasGlobal = Has<GlobalTransformComponent>(Entity);
    if (Transform != nullptr && !HasGlobal) {
        RegisterComponent<GlobalTransformComponent>().EmplaceOrReplace(
            Entity,
            GlobalTransformComponent{
                .Position = Transform->Position,
                .Rotation = Transform->Rotation,
                .Scale = Transform->Scale,
                .TeleportSerial = Transform->TeleportSerial,
            }
        );
    } else if (Transform == nullptr && HasGlobal) {
        (void)FindPool<GlobalTransformComponent>()->Remove(Entity);
    }
    const bool HasGlobalVisibility = Has<GlobalVisibilityComponent>(Entity);
    if (Transform != nullptr && !HasGlobalVisibility) {
        // Until the next SyncTransforms applies the parents' Visibility, only the entity's own counts.
        const auto* OwnVisibility = TryGet<VisibilityComponent>(Entity);
        RegisterComponent<GlobalVisibilityComponent>().EmplaceOrReplace(
            Entity,
            GlobalVisibilityComponent{.Visible = OwnVisibility == nullptr || OwnVisibility->Value != Visibility::Hidden}
        );
    } else if (Transform == nullptr && HasGlobalVisibility) {
        (void)FindPool<GlobalVisibilityComponent>()->Remove(Entity);
    }
}

void World::StepKinematicMotion(f64 DeltaSec) {
    const f64 EffectiveDeltaSec = DeltaSec;
    if (EffectiveDeltaSec == 0.0) {
        return;
    }

    Each<TransformComponent, KinematicMotionComponent>([EffectiveDeltaSec](
                                                           EntityId /*Entity*/,
                                                           TransformComponent& Transform,
                                                           const KinematicMotionComponent& Motion
                                                       ) {
        if (!Motion.Enabled) {
            return;
        }

        const core::DVec3 WorldDelta{
            static_cast<f64>(Motion.LinearVelocity.x) * EffectiveDeltaSec,
            static_cast<f64>(Motion.LinearVelocity.y) * EffectiveDeltaSec,
            static_cast<f64>(Motion.LinearVelocity.z) * EffectiveDeltaSec,
        };
        // Velocities are in the space Transform lives in: the parent's for a child, the world's for a root.
        Transform.Position = Transform.Position.Translated(WorldDelta);

        const f32 AngularSpeed = glm::length(Motion.AngularVelocityRadPerSec);
        if (AngularSpeed > 1e-7f) {
            const core::Vec3 Axis = Motion.AngularVelocityRadPerSec / AngularSpeed;
            const f32 Angle = AngularSpeed * static_cast<f32>(EffectiveDeltaSec);
            const core::Quat DeltaRotation = glm::angleAxis(Angle, Axis);
            Transform.Rotation = glm::normalize(DeltaRotation * Transform.Rotation);
        }
    });
}

void World::SyncTransforms() {
    PLANA_PROFILE_SCOPE("World::SyncTransforms");
    auto* TransformPool = FindPool<TransformComponent>();
    if (TransformPool == nullptr || TransformPool->Size() == 0) {
        return;
    }
    ComponentPool<GlobalTransformComponent>& GlobalPool = RegisterComponent<GlobalTransformComponent>();
    ComponentPool<GlobalVisibilityComponent>& GlobalVisibilityPool = RegisterComponent<GlobalVisibilityComponent>();
    const ComponentPool<ChildOfComponent>* ChildOfPool = FindPool<ChildOfComponent>();
    const ComponentPool<VisibilityComponent>* VisibilityPool = FindPool<VisibilityComponent>();
    const ComponentPool<BoneSocketRuntimeComponent>* SocketPool = FindPool<BoneSocketRuntimeComponent>();

    // Resolve parent chains up to MaxTransformParentDepth deterministically, each parent before its children. An
    // entity whose parent is missing, too deep or part of a cycle is placed as a root (its Transform is world).
    const std::vector<EntityId> Ordered = GetAliveEntitiesSorted();
    std::vector<u8> VisitState(Slots.size(), 0u);  // 0 = unvisited, 1 = visiting, 2 = resolved

    const auto ResolveEntity = [&](auto& Self, EntityId Entity, u32 Depth) -> void {
        if (!Entity.IsValid() || Entity.Index >= Slots.size() || VisitState[Entity.Index] != 0u) {
            return;
        }
        const TransformComponent* Local = TransformPool->TryGet(Entity);
        if (Local == nullptr) {
            VisitState[Entity.Index] = 2u;
            return;
        }
        VisitState[Entity.Index] = 1u;

        GlobalTransformComponent Result{
            .Position = Local->Position,
            .Rotation = Local->Rotation,
            .Scale = Local->Scale,
            .TeleportSerial = Local->TeleportSerial,
        };
        const VisibilityComponent* OwnVisibility = VisibilityPool != nullptr ? VisibilityPool->TryGet(Entity) : nullptr;
        const Visibility Own = OwnVisibility != nullptr ? OwnVisibility->Value : Visibility::Inherited;
        bool Visible = (Own != Visibility::Hidden);
        const ChildOfComponent* ChildOf = ChildOfPool != nullptr ? ChildOfPool->TryGet(Entity) : nullptr;
        if (ChildOf != nullptr && ChildOf->Parent.IsSet() && Depth < MaxTransformParentDepth) {
            const EntityId ParentEntity = Resolve(ChildOf->Parent);
            if (ParentEntity.IsValid() && ParentEntity != Entity && ParentEntity.Index < Slots.size() &&
                VisitState[ParentEntity.Index] != 1u) {
                Self(Self, ParentEntity, Depth + 1u);
                if (const GlobalTransformComponent* Parent = GlobalPool.TryGet(ParentEntity); Parent != nullptr) {
                    // A child's Position is an offset in the parent's space: small, so float math is exact enough.
                    core::Vec3 LocalOffset{Local->Position.OffsetFrom(core::WorldPosition64{})};
                    core::Quat LocalRotation = Local->Rotation;
                    core::Vec3 LocalScale = Local->Scale;
                    // A bone socket sits between the parent and the child's own Transform.
                    if (const BoneSocketRuntimeComponent* Socket =
                            SocketPool != nullptr ? SocketPool->TryGet(Entity) : nullptr;
                        Socket != nullptr && Socket->Found) {
                        LocalOffset = Socket->OffsetM + Socket->Rotation * (Socket->Scale * LocalOffset);
                        LocalRotation = glm::normalize(Socket->Rotation * LocalRotation);
                        LocalScale = Socket->Scale * LocalScale;
                    }
                    Result.Position = Parent->Position.Translated(Parent->Rotation * (Parent->Scale * LocalOffset));
                    Result.Rotation = glm::normalize(Parent->Rotation * LocalRotation);
                    Result.Scale = Parent->Scale * LocalScale;
                    Result.TeleportSerial = Parent->TeleportSerial + Local->TeleportSerial;
                }
                if (const GlobalVisibilityComponent* ParentVisibility = GlobalVisibilityPool.TryGet(ParentEntity);
                    ParentVisibility != nullptr && Own == Visibility::Inherited) {
                    Visible = ParentVisibility->Visible;
                }
            }
        }
        if (GlobalTransformComponent* Existing = GlobalPool.TryGet(Entity); Existing != nullptr) {
            *Existing = Result;
        } else {
            GlobalPool.EmplaceOrReplace(Entity, Result);  // Only for a Transform added straight into its pool.
        }
        if (GlobalVisibilityComponent* Existing = GlobalVisibilityPool.TryGet(Entity); Existing != nullptr) {
            Existing->Visible = Visible;
        } else {
            GlobalVisibilityPool.EmplaceOrReplace(Entity, GlobalVisibilityComponent{.Visible = Visible});
        }
        VisitState[Entity.Index] = 2u;
    };

    for (const EntityId Entity : Ordered) {
        ResolveEntity(ResolveEntity, Entity, 0u);
    }
}

bool World::IsVisible(EntityId Entity) const {
    const auto* Global = TryGet<GlobalVisibilityComponent>(Entity);
    return Global == nullptr || Global->Visible;
}

bool World::ValidateParent(EntityId Entity, const core::Uuid& ParentUuid, std::string& OutError) const {
    if (!ParentUuid.IsValid()) {
        return true;
    }
    const core::Uuid SelfId = GetUuid(Entity);
    core::Uuid Walk = ParentUuid;
    for (u32 Depth = 1; Walk.IsValid(); ++Depth) {
        if (SelfId.IsValid() && Walk == SelfId) {
            OutError = "ChildOf.parent would make the entity its own ancestor (cycle)";
            return false;
        }
        if (Depth > MaxTransformParentDepth) {
            OutError = std::format(
                "ChildOf chain is deeper than {} levels (World::SyncTransforms stops there)",
                MaxTransformParentDepth
            );
            return false;
        }
        const EntityId WalkEntity = FindEntityByUuid(Walk);
        if (!WalkEntity.IsValid()) {
            OutError = std::format("ChildOf.parent '{}' is not an alive entity", Walk.ToString());
            return false;
        }
        const auto* WalkChildOf = TryGet<ChildOfComponent>(WalkEntity);
        Walk = WalkChildOf != nullptr ? WalkChildOf->Parent.Id : core::Uuid{};
    }
    return true;
}

std::string World::FindRootOnlyComponent(EntityId Entity) const {
    for (const auto& Pool : Pools) {
        if (Pool->GetTypeDescriptor().RootOnly && Pool->Contains(Entity)) {
            return Pool->GetTypeDescriptor().Name;
        }
    }
    return {};
}

std::string World::FindComponentRuleErrors(
    EntityId Entity,
    const core::Json& AddedComponents,
    std::span<const std::string> RemovedComponents
) const {
    std::set<std::string> Held;
    if (Entity.IsValid()) {
        for (const auto& Pool : Pools) {
            if (Pool->Contains(Entity)) {
                Held.insert(Pool->GetTypeDescriptor().Name);
            }
        }
    }
    if (AddedComponents.IsObject()) {
        for (const auto& [ComponentName, Payload] : AddedComponents.Members()) {
            (void)Payload;
            Held.insert(ComponentName);
        }
    }
    for (const std::string& Removed : RemovedComponents) {
        Held.erase(Removed);
    }
    std::string Missing;
    // Each conflicting pair once, in name order, whichever of the two declares it.
    std::set<std::pair<std::string, std::string>> Conflicts;
    for (const std::string& ComponentName : Held) {
        const IComponentPool* Pool = FindPoolByName(ComponentName);
        if (Pool == nullptr) {
            continue;
        }
        std::string Lacking;
        for (const std::string& Required : Pool->GetTypeDescriptor().RequiredComponents) {
            if (!Held.contains(Required)) {
                Lacking += Lacking.empty() ? Required : ", " + Required;
            }
        }
        if (!Lacking.empty()) {
            Missing += std::format("{}{} needs {}", Missing.empty() ? "" : "; ", ComponentName, Lacking);
        }
        for (const std::string& Conflicting : Pool->GetTypeDescriptor().ConflictingComponents) {
            if (Held.contains(Conflicting)) {
                Conflicts.insert(std::minmax(ComponentName, Conflicting));
            }
        }
    }
    std::string Errors;
    if (!Missing.empty()) {
        Errors = Missing + " (add the missing components in the same edit, or remove the components that need them)";
    }
    for (const auto& [First, Second] : Conflicts) {
        Errors += std::format(
            "{}{} conflicts with {} (an entity holds only one of them: remove one)",
            Errors.empty() ? "" : "; ",
            First,
            Second
        );
    }
    return Errors;
}

std::string World::FindAllComponentRuleErrors() const {
    std::string Report;
    for (const EntityId Entity : GetAliveEntitiesSorted()) {
        const std::string Missing = FindComponentRuleErrors(Entity);
        if (Missing.empty()) {
            continue;
        }
        const auto* Name = TryGet<NameComponent>(Entity);
        Report += std::format(
            "{}entity {} ({}): {}",
            Report.empty() ? "" : "\n",
            GetUuid(Entity).ToString(),
            Name != nullptr ? Name->Name : std::string{},
            Missing
        );
    }
    return Report;
}

std::string World::RecheckComponentRules() const {
    u64 Signature = AliveCount;
    for (const auto& Pool : Pools) {
        Signature = Signature * 1099511628211ULL + Pool->Size();
    }
    if (Signature == LastComponentRuleCheckSignature) {
        return {};
    }
    LastComponentRuleCheckSignature = Signature;
    return FindAllComponentRuleErrors();
}

core::Json World::Inspect() const {
    core::Json PoolStats = core::Json::MakeObject();
    for (const auto& Pool : Pools) {
        PoolStats[Pool->GetTypeDescriptor().Name] = Pool->Size();
    }

    return core::Json{
        {"subsystem", "plana::world::World"},
        {"scene_name", SceneName},
        {"required_game_module", RequiredGameModule},
        {"deterministic_seed", DeterministicSeed},
        {"uuid_namespace", UuidNamespace},
        {"uuid_counter", NextUuidCounter},
        {"alive_entities", AliveCount},
        {"allocated_entity_slots", Slots.size()},
        {"recycled_entity_slots", FreeIndices.size()},
        {"component_counts", std::move(PoolStats)},
        {"resource_count", Resources.size()},
        {"debug_draw", DebugDraws.Inspect()},
    };
}

std::vector<EntityId> World::CollectIterationCandidates(std::span<const IComponentPool* const> IteratedPools) const {
    const bool AnyMissing = std::ranges::any_of(IteratedPools, [](const IComponentPool* Pool) {
        return Pool == nullptr;
    });
    if (AnyMissing) {
        return {};
    }
    std::vector<EntityId> Candidates;
    Candidates.reserve(IteratedPools.front()->Size());
    for (const EntityId Entity : IteratedPools.front()->GetDenseEntities()) {
        const bool HasAll =
            IsAlive(Entity) && std::ranges::all_of(IteratedPools.subspan(1), [Entity](const IComponentPool* Pool) {
                return Pool->Contains(Entity);
            });
        if (HasAll) {
            Candidates.push_back(Entity);
        }
    }
    std::ranges::sort(Candidates);
    return Candidates;
}

World::IterationGuard::IterationGuard(
    const World& InLockedWorld,
    std::span<const IComponentPool* const> InPools
) noexcept
    : LockedWorld(InLockedWorld)
    , LockedPools(InPools) {
    ++LockedWorld.IterationLockDepth;
    for (const IComponentPool* Pool : LockedPools) {
        Pool->LockIteration();
    }
}

World::IterationGuard::~IterationGuard() noexcept {
    for (const IComponentPool* Pool : LockedPools) {
        Pool->UnlockIteration();
    }
    PLANA_ASSERT(LockedWorld.IterationLockDepth > 0, "Unbalanced World::IterationLockDepth");
    --LockedWorld.IterationLockDepth;
}

}  // namespace plana::world
