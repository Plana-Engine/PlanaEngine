#include "plana/world/World.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <utility>

#include "plana/core/Profiler.h"
#include "plana/world/TimelineComponent.h"

namespace plana::world {

void WorldLifecycleSubscription::Reset() noexcept {
    if (HookId != 0) {
        if (const std::shared_ptr<World*> Locked = WorldToken.lock()) {
            if (*Locked != nullptr) {
                (*Locked)->RemoveLifecycleHook(HookId);
            }
        }
        HookId = 0;
    }
    WorldToken.reset();
}

World::World(u64 InDeterministicSeed)
    : DeterministicSeed(InDeterministicSeed)
    , AliveToken(std::make_shared<World*>(this)) {
    // Reserve built-in engine components in deterministic registration order.
    RegisterComponent<NameComponent>();
    RegisterComponent<TransformComponent>();
    RegisterComponent<StaticMeshComponent>();
    RegisterComponent<EnvironmentComponent>();
    RegisterComponent<CameraComponent>();
    RegisterComponent<DirectionalLightComponent>();
    RegisterComponent<KinematicMotionComponent>();
    RegisterComponent<PointLightComponent>();
    RegisterComponent<SpotLightComponent>();
    RegisterComponent<TimelineComponent>();
    RegisterComponent<ParticleEmitterComponent>();
    RegisterComponent<ReflectionProbeComponent>();
}

World::~World() noexcept {
    if (AliveToken) {
        *AliveToken = nullptr;
        AliveToken.reset();
    }
}

void World::SetDeterministicSeed(u64 InSeed) noexcept {
    DeterministicSeed = InSeed;
}

EntityId World::CreateEntity(std::string_view Name, core::Uuid ExplicitUuid) {
    if (AccessRecorder != nullptr) {
        AccessRecorder->RecordStructuralChange();
    }
    core::Uuid AssignedUuid = ExplicitUuid;
    if (!AssignedUuid.IsValid()) {
        do {
            ++NextUuidCounter;
            AssignedUuid = core::Uuid::FromSeed(DeterministicSeed, NextUuidCounter);
        } while (UuidToEntity.contains(AssignedUuid));
    } else if (const auto Existing = UuidToEntity.find(AssignedUuid); Existing != UuidToEntity.end()) {
        // Guarantee UUID uniqueness: if already alive, return the existing entity handle.
        if (IsAlive(Existing->second)) {
            if (!Name.empty()) {
                if (auto* ExistingName = TryGet<NameComponent>(Existing->second)) {
                    ExistingName->Name = std::string(Name);
                } else {
                    NameComponent NewName{};
                    NewName.Name = std::string(Name);
                    AddOrReplace<NameComponent>(Existing->second, std::move(NewName));
                }
            }
            return Existing->second;
        }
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

    if (!OnCreatedCallbacks.empty()) {
        const std::vector<LifecycleHookEntry> HooksSnapshot = OnCreatedCallbacks;
        for (const LifecycleHookEntry& Entry : HooksSnapshot) {
            Entry.Callback(*this, Handle, AssignedUuid);
        }
    }
    return Handle;
}

bool World::DestroyEntity(EntityId Entity) {
    PLANA_ASSERT(
        IterationLockDepth == 0,
        "DestroyEntity cannot be called during World::EachDeterministic; call "
        "QueueDestroyEntity() instead"
    );
    if (!IsAlive(Entity)) {
        return false;
    }
    if (AccessRecorder != nullptr) {
        AccessRecorder->RecordStructuralChange();
    }

    EntitySlot& Slot = Slots[Entity.Index];
    const core::Uuid OldUuid = Slot.Id;

    if (!OnDestroyedCallbacks.empty()) {
        const std::vector<LifecycleHookEntry> HooksSnapshot = OnDestroyedCallbacks;
        for (const LifecycleHookEntry& Entry : HooksSnapshot) {
            Entry.Callback(*this, Entity, OldUuid);
        }
    }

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
    return true;
}

void World::Clear() {
    PLANA_ASSERT(IterationLockDepth == 0, "World::Clear() cannot be called during World::EachDeterministic");
    if (!OnDestroyedCallbacks.empty()) {
        const std::vector<EntityId> AllAlive = GetAliveEntitiesSorted();
        const std::vector<LifecycleHookEntry> HooksSnapshot = OnDestroyedCallbacks;
        for (const EntityId Entity : AllAlive) {
            for (const LifecycleHookEntry& Entry : HooksSnapshot) {
                Entry.Callback(*this, Entity, Slots[Entity.Index].Id);
            }
        }
    }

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
    PendingDestroys.clear();
    DebugDraws.Clear();
    AliveCount = 0;
    NextUuidCounter = 0;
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

void World::QueueDestroyEntity(EntityId Entity) {
    if (Entity.IsValid()) {
        PendingDestroys.push_back(Entity);
    }
}

void World::FlushCommands() {
    PLANA_ASSERT(IterationLockDepth == 0, "World::FlushCommands() cannot be called during World::EachDeterministic");
    if (PendingDestroys.empty()) {
        return;
    }
    PLANA_PROFILE_SCOPE("World::FlushCommands");
    while (!PendingDestroys.empty()) {
        std::vector<EntityId> Batch;
        Batch.swap(PendingDestroys);

        std::ranges::sort(Batch);
        const auto UniqueSubrange = std::ranges::unique(Batch);
        Batch.erase(UniqueSubrange.begin(), UniqueSubrange.end());
        for (const EntityId Entity : Batch) {
            (void)DestroyEntity(Entity);
        }
    }
}

LifecycleHookId World::AddOnEntityCreated(EntityLifecycleCallback Callback) {
    if (!Callback) {
        return 0;
    }
    return AddOnEntityCreated([Function =
                                   std::move(Callback)](World& /*SourceWorld*/, EntityId Entity, const core::Uuid& Id) {
        Function(Entity, Id);
    });
}

LifecycleHookId World::AddOnEntityCreated(WorldEntityCallback Callback) {
    if (!Callback) {
        return 0;
    }
    const LifecycleHookId AssignedId = NextHookId++;
    OnCreatedCallbacks.push_back(LifecycleHookEntry{.Id = AssignedId, .Callback = std::move(Callback)});
    return AssignedId;
}

LifecycleHookId World::AddOnEntityDestroyed(EntityLifecycleCallback Callback) {
    if (!Callback) {
        return 0;
    }
    return AddOnEntityDestroyed(
        [Function = std::move(Callback)](World& /*SourceWorld*/, EntityId Entity, const core::Uuid& Id) {
            Function(Entity, Id);
        }
    );
}

LifecycleHookId World::AddOnEntityDestroyed(WorldEntityCallback Callback) {
    if (!Callback) {
        return 0;
    }
    const LifecycleHookId AssignedId = NextHookId++;
    OnDestroyedCallbacks.push_back(LifecycleHookEntry{.Id = AssignedId, .Callback = std::move(Callback)});
    return AssignedId;
}

WorldLifecycleSubscription World::SubscribeEntityCreated(WorldEntityCallback Callback) {
    const LifecycleHookId Id = AddOnEntityCreated(std::move(Callback));
    if (Id == 0) {
        return {};
    }
    return {AliveToken, Id};
}

WorldLifecycleSubscription World::SubscribeEntityDestroyed(WorldEntityCallback Callback) {
    const LifecycleHookId Id = AddOnEntityDestroyed(std::move(Callback));
    if (Id == 0) {
        return {};
    }
    return {AliveToken, Id};
}

void World::RemoveLifecycleHook(LifecycleHookId HookId) noexcept {
    if (HookId == 0) {
        return;
    }
    std::erase_if(OnCreatedCallbacks, [HookId](const LifecycleHookEntry& Entry) {
        return Entry.Id == HookId;
    });
    std::erase_if(OnDestroyedCallbacks, [HookId](const LifecycleHookEntry& Entry) {
        return Entry.Id == HookId;
    });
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

nlohmann::json World::SerializeEntity(EntityId Entity, core::FieldFlags RequiredFlag) const {
    if (!IsAlive(Entity)) {
        return nlohmann::json{};
    }

    nlohmann::json ComponentsObject = nlohmann::json::object();
    const auto SortedDescriptors = GetRegisteredComponents();
    for (const core::TypeDescriptor* Description : SortedDescriptors) {
        if (Description->Name == "Name" ||
            (Description->RuntimeOnly && core::HasFieldFlag(RequiredFlag, core::FieldFlags::Serializable))) {
            continue;
        }
        const IComponentPool* Pool = FindPoolByName(Description->Name);
        nlohmann::json ComponentJson;
        if (Pool != nullptr && Pool->SerializeEntityJson(Entity, ComponentJson, RequiredFlag)) {
            ComponentsObject[Description->Name] = std::move(ComponentJson);
        }
    }

    std::string NameString;
    std::string TagString;
    if (const auto* EntityName = TryGet<NameComponent>(Entity)) {
        NameString = EntityName->Name;
        TagString = EntityName->Tag;
    }

    return nlohmann::json{
        {"uuid", Slots[Entity.Index].Id.ToString()},
        {"name", std::move(NameString)},
        {"tag", std::move(TagString)},
        {"components", std::move(ComponentsObject)},
    };
}

bool World::ValidateEntityComponentsJson(
    EntityId Entity,
    const nlohmann::json& ComponentsJson,
    std::string& OutError,
    core::FieldFlags RequiredFlag
) const {
    if (Entity.IsValid() && !IsAlive(Entity)) {
        OutError = "target entity is not alive";
        return false;
    }
    if (!ComponentsJson.is_object()) {
        OutError = "'components' must be a JSON object";
        return false;
    }

    for (const auto& [ComponentName, ComponentPayload] : ComponentsJson.items()) {
        const IComponentPool* Pool = FindPoolByName(ComponentName);
        if (Pool == nullptr) {
            OutError = std::format("unknown component type '{}'", ComponentName);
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
    const nlohmann::json& ComponentsJson,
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
    for (const auto& [ComponentName, ComponentPayload] : ComponentsJson.items()) {
        IComponentPool* Pool = FindPoolByName(ComponentName);
        if (Pool == nullptr || !Pool->PatchOrEmplaceJson(Entity, ComponentPayload, OutError, RequiredFlag)) {
            return false;
        }
    }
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
        ResolvedPools.push_back(Pool);
    }

    for (IComponentPool* Pool : ResolvedPools) {
        (void)Pool->Remove(Entity);
    }
    return true;
}

void World::StepKinematicMotion(f64 FixedDeltaSec, f64 SpeedScale) {
    const f64 EffectiveDeltaSec = FixedDeltaSec * SpeedScale;
    if (EffectiveDeltaSec == 0.0) {
        return;
    }

    EachDeterministic<TransformComponent, KinematicMotionComponent>([EffectiveDeltaSec](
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
        if (Transform.ParentUuid.IsValid()) {
            Transform.LocalOffset += Motion.LinearVelocity * static_cast<f32>(EffectiveDeltaSec);
        } else {
            Transform.Position = Transform.Position.Translated(WorldDelta);
        }

        const f32 AngularSpeed = glm::length(Motion.AngularVelocityRad);
        if (AngularSpeed > 1e-7f) {
            const core::Vec3 Axis = Motion.AngularVelocityRad / AngularSpeed;
            const f32 Angle = AngularSpeed * static_cast<f32>(EffectiveDeltaSec);
            const core::Quat DeltaRotation = glm::angleAxis(Angle, Axis);
            if (Transform.ParentUuid.IsValid()) {
                Transform.LocalRotation = glm::normalize(DeltaRotation * Transform.LocalRotation);
            } else {
                Transform.Rotation = glm::normalize(DeltaRotation * Transform.Rotation);
            }
        }
    });
}

void World::SyncTransforms() {
    PLANA_PROFILE_SCOPE("World::SyncTransforms");
    auto* TransformPool = FindPool<TransformComponent>();
    if (TransformPool == nullptr || TransformPool->Size() == 0) {
        return;
    }

    // Resolve parent-child chains up to MaxTransformParentDepth deterministically, evaluating each parent once
    // before its children and guarding against cycles.
    const std::vector<EntityId> Ordered = GetAliveEntitiesSorted();
    std::vector<u8> VisitState(Slots.size(), 0u);  // 0 = unvisited, 1 = visiting, 2 = resolved

    const auto ResolveEntity = [&](auto& Self, EntityId Entity, u32 Depth) -> void {
        if (!Entity.IsValid() || Entity.Index >= Slots.size() || Depth > MaxTransformParentDepth) {
            return;
        }
        if (VisitState[Entity.Index] != 0u) {
            return;
        }
        VisitState[Entity.Index] = 1u;

        TransformComponent* Child = TransformPool->TryGet(Entity);
        if (Child != nullptr && Child->ParentUuid.IsValid()) {
            const EntityId ParentEntity = FindEntityByUuid(Child->ParentUuid);
            if (ParentEntity.IsValid() && ParentEntity != Entity && ParentEntity.Index < Slots.size() &&
                VisitState[ParentEntity.Index] != 1u) {
                Self(Self, ParentEntity, Depth + 1u);
                if (const TransformComponent* Parent = TransformPool->TryGet(ParentEntity); Parent != nullptr) {
                    const core::Vec3 ScaledOffset = Parent->Scale * Child->LocalOffset;
                    const core::Vec3 RotatedOffset = Parent->Rotation * ScaledOffset;
                    Child->Position = Parent->Position.Translated(RotatedOffset);
                    Child->Rotation = glm::normalize(Parent->Rotation * Child->LocalRotation);
                }
            }
        }

        VisitState[Entity.Index] = 2u;
    };

    for (const EntityId Entity : Ordered) {
        ResolveEntity(ResolveEntity, Entity, 0u);
    }
}

nlohmann::json World::Inspect() const {
    nlohmann::json PoolStats = nlohmann::json::object();
    for (const auto& Pool : Pools) {
        PoolStats[Pool->GetTypeDescriptor().Name] = Pool->Size();
    }

    return nlohmann::json{
        {"subsystem", "plana::world::World"},
        {"scene_name", SceneName},
        {"required_game_module", RequiredGameModule},
        {"deterministic_seed", DeterministicSeed},
        {"alive_entities", AliveCount},
        {"allocated_entity_slots", Slots.size()},
        {"recycled_entity_slots", FreeIndices.size()},
        {"component_counts", std::move(PoolStats)},
        {"resource_count", Resources.size()},
        {"debug_draw", DebugDraws.Inspect()},
    };
}

}  // namespace plana::world
