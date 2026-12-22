#include "plana/world/World.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "TransformSync.h"
#include "WorldWriteKey.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/Particles.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/Sound.h"

namespace plana::world {

World::World(u64 InDeterministicSeed)
    : DeterministicSeed(InDeterministicSeed) {
    RegisterComponent<NameComponent>();
    RegisterComponent<TagComponent>();
    RegisterComponent<TransformComponent>();
    RegisterComponent<GlobalTransformComponent>();
    RegisterComponent<GlobalTransformRuntimeComponent>();
    RegisterComponent<ChildOfComponent>();
    RegisterComponent<BoneSocketComponent>();
    RegisterComponent<BoneSocketRuntimeComponent>();
    RegisterComponent<MeshComponent>();
    RegisterComponent<MaterialOverrideComponent>();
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
    RegisterComponent<DirectionalLightRuntimeComponent>();
    RegisterComponent<PointLightComponent>();
    RegisterComponent<SpotLightComponent>();
    RegisterComponent<DecalComponent>();
    RegisterComponent<SequencePlayerComponent>();
    RegisterComponent<FootstepSoundComponent>();
    RegisterComponent<ReverbZoneComponent>();
    RegisterComponent<AmbientSoundComponent>();
    RegisterComponent<ParticleEffectComponent>();
    RegisterComponent<ParticleEffectRuntimeComponent>();
    RegisterComponent<SequencePlayerRuntimeComponent>();
    RegisterComponent<ReflectionProbeComponent>();
    RegisterComponent<GiVolumeComponent>();
    RegisterComponent<PrefabComponent>();
    RegisterComponent<RuntimeSpawnedComponent>();
    RegisterRequest<SequencePlayRequest>();
    RegisterRequest<SoundPlayRequest>();
    RegisterRequest<ParticleBurstRequest>();
    TransformCache = std::make_unique<TransformSyncCache>(*this);
    SetService(*TransformCache);
}

World::~World() noexcept = default;

void World::SetDeterministicSeed(u64 InSeed) noexcept {
    DeterministicSeed = InSeed;
}

EntityId World::Spawn(std::string_view Name) {
    return SpawnUnchecked(Name, TakeSeededUuid());
}

EntityId World::SpawnAtRuntime(const runtime::RuntimeWriteKey&, std::string_view Name, core::Uuid Id) {
    const EntityId Entity = SpawnWithUuid(Name, Id);
    if (!Entity.IsValid()) {
        return Entity;
    }
    (void)AddOrReplaceComponent<RuntimeSpawnedComponent>(Entity);
    return Entity;
}

bool World::IsSpawnedAtRuntime(EntityId Entity) const noexcept {
    return TryGet<RuntimeSpawnedComponent>(Entity) != nullptr;
}

core::Uuid World::TakeSeededUuid() {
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
    u32 SlotIndex = 0;
    if (!FreeIndices.empty()) {
        SlotIndex = FreeIndices.top();
        FreeIndices.pop();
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
    const std::span<const EntityId> DenseEntities = ChildOfPool->GetDenseEntities();
    const std::span<const ChildOfComponent> DenseParents = ChildOfPool->GetDenseComponents();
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

    FreeIndices.push(Entity.Index);
    --AliveCount;
}

void World::Clear() {
    PLANA_ASSERT(IterationLockDepth == 0, "World::Clear() cannot be called during World::Each");
    for (auto& Pool : Pools) {
        Pool->Clear();
    }

    std::vector<u32> Indices;
    Indices.reserve(Slots.size());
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
        Indices.push_back(Index);
    }
    FreeIndices = decltype(FreeIndices)(std::greater<>{}, std::move(Indices));

    UuidToEntity.clear();
    PendingCommands.PendingPrefabSpawns.clear();
    PendingCommands.PendingComponentEdits.clear();
    PendingCommands.PendingDespawns.clear();
    for (auto& [Type, Queue] : EventQueues) {
        Queue->Clear();
    }
    for (const GameResourceSlot& Slot : GameResources) {
        Slot.Reset(*this);
    }
    DebugDraws.Clear();
    AliveCount = 0;
    NextUuidCounter = 0;
}

core::Result<World::Snapshot> World::CaptureSnapshot() const {
    PLANA_ASSERT(IterationLockDepth == 0, "World::CaptureSnapshot() cannot be called during World::Each");
    if (!PendingCommands.PendingPrefabSpawns.empty() || !PendingCommands.PendingComponentEdits.empty() ||
        !PendingCommands.PendingDespawns.empty()) {
        return core::Fail(core::ErrorCode::Refused, "the World has commands waiting; capture between ticks");
    }
    Snapshot Saved;
    Saved.Slots = Slots;
    auto Free = FreeIndices;
    Saved.FreeIndices.reserve(Free.size());
    for (; !Free.empty(); Free.pop()) {
        Saved.FreeIndices.push_back(Free.top());
    }
    Saved.AliveCount = AliveCount;
    Saved.NextUuidCounter = NextUuidCounter;
    Saved.UuidToEntity = UuidToEntity;
    Saved.Pools.reserve(Pools.size());
    for (const auto& Pool : Pools) {
        Saved.Pools.push_back(Pool->CloneFull());
    }
    for (const auto& [Type, Copy] : ResourceCopies) {
        if (const auto Found = Resources.find(Type); Found != Resources.end()) {
            Saved.Resources.emplace(Type, Copy.Clone(Found->second.get()));
        }
    }
    for (const auto& [Type, Queue] : EventQueues) {
        std::unique_ptr<IEventQueue> Entries = Queue->CloneEntries();
        if (Entries == nullptr) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "'{}' has entries waiting that can't be copied; capture between ticks",
                    Queue->Descriptor->Name
                )
            );
        }
        Saved.EventQueues.emplace(Type, std::move(Entries));
    }
    return Saved;
}

core::Result<void> World::RestoreSnapshot(const Snapshot& Saved) {
    PLANA_ASSERT(IterationLockDepth == 0, "World::RestoreSnapshot() cannot be called during World::Each");
    if (Saved.Pools.size() != Pools.size()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("the snapshot has {} component pools and the World {}", Saved.Pools.size(), Pools.size())
        );
    }
    for (usize Index = 0; Index < Pools.size(); ++Index) {
        if (Saved.Pools[Index]->GetCppType() != Pools[Index]->GetCppType()) {
            return core::Fail(core::ErrorCode::Refused, "the snapshot's component pools are in another order");
        }
    }
    std::vector<core::Json> TuningsBefore;
    TuningsBefore.reserve(Tunings.size());
    for (const TuningSlot& Slot : Tunings) {
        TuningsBefore.push_back(Slot.Descriptor->ToJson(Slot.Find(*this), core::FieldFilter::All));
    }
    for (usize Index = 0; Index < Pools.size(); ++Index) {
        Pools[Index]->RestoreFrom(*Saved.Pools[Index]);
    }
    Slots = Saved.Slots;
    FreeIndices = decltype(FreeIndices)(std::greater<>{}, std::vector<u32>(Saved.FreeIndices));
    AliveCount = Saved.AliveCount;
    NextUuidCounter = Saved.NextUuidCounter;
    UuidToEntity = Saved.UuidToEntity;
    for (const auto& [Type, Copy] : ResourceCopies) {
        const auto Kept = Saved.Resources.find(Type);
        const auto Current = Resources.find(Type);
        if (Kept == Saved.Resources.end()) {
            if (Current != Resources.end()) {
                Resources.erase(Current);
            }
        } else if (Current != Resources.end()) {
            Copy.Assign(Current->second.get(), Kept->second.get());
        } else {
            Resources.emplace(Type, Copy.Clone(Kept->second.get()));
        }
    }
    for (auto& [Type, Queue] : EventQueues) {
        if (const auto Kept = Saved.EventQueues.find(Type); Kept != Saved.EventQueues.end()) {
            Queue->RestoreEntries(*Kept->second);
        } else {
            Queue->Clear();
        }
    }
    // Only a tuning the restore changed tells its readers to apply it again, as a tuning edit does.
    for (usize Index = 0; Index < Tunings.size(); ++Index) {
        TuningSlot& Slot = Tunings[Index];
        if (Slot.Descriptor->ToJson(Slot.Find(*this), core::FieldFilter::All) != TuningsBefore[Index]) {
            ++Slot.Revision;
        }
    }
    PendingCommands.PendingPrefabSpawns.clear();
    PendingCommands.PendingComponentEdits.clear();
    PendingCommands.PendingDespawns.clear();
    DebugDraws.Clear();
    if (TransformCache != nullptr) {
        TransformCache->Invalidate();
    }
    return {};
}

const TuningSlot* World::FindTuning(std::string_view Name) const noexcept {
    const auto Found = std::ranges::find(Tunings, Name, &TuningSlot::Name);
    return Found == Tunings.end() ? nullptr : &*Found;
}

namespace {

core::Result<void> WriteTuning(
    World& Target,
    std::vector<TuningSlot>& Tunings,
    std::string_view Name,
    const core::Json& Values,
    bool OverDefaults
) {
    const auto Found = std::ranges::find(Tunings, Name, &TuningSlot::Name);
    if (Found == Tunings.end()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("unknown tuning '{}'", Name));
    }
    if (!Values.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' tuning values must be a JSON object", Name));
    }
    if (core::Result<void> Written = Found->Write(Target, Values, OverDefaults); !Written) {
        return Written;
    }
    ++Found->Revision;
    return {};
}

}  // namespace

core::Result<void> World::PatchTuning(std::string_view Name, const core::Json& Values) {
    return WriteTuning(*this, Tunings, Name, Values, false);
}

core::Result<void> World::ReplaceTuning(std::string_view Name, const core::Json& Values) {
    return WriteTuning(*this, Tunings, Name, Values, true);
}

core::Json World::TuningToJson(std::string_view Name, core::FieldFilter Filter) const {
    const TuningSlot* const Slot = FindTuning(Name);
    return Slot != nullptr ? Slot->Descriptor->ToJson(Slot->Find(*this), Filter) : core::Json{};
}

core::Result<void> World::SendRequestJson(std::string_view TypeName, const core::Json& Fields) {
    const auto Found = RequestQueuesByName.find(core::StringId::FromText(TypeName));
    if (Found == RequestQueuesByName.end()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Unknown request type '{}'", TypeName));
    }
    return Found->second->PushJson(Fields);
}

namespace {

template <typename QueueMap>
[[nodiscard]] std::vector<const core::TypeDescriptor*> SortedDescriptors(const QueueMap& QueuesByName) {
    std::vector<const core::TypeDescriptor*> Types;
    Types.reserve(QueuesByName.size());
    for (const auto& [Name, Queue] : QueuesByName) {
        Types.push_back(Queue->Descriptor);
    }
    std::ranges::sort(Types, {}, &core::TypeDescriptor::Name);
    return Types;
}

}  // namespace

std::vector<const core::TypeDescriptor*> World::GetRequestTypes() const {
    return SortedDescriptors(RequestQueuesByName);
}

core::Json World::WaitingRequestsToJson() const {
    core::Json Waiting = core::Json::MakeArray();
    for (const core::TypeDescriptor* const Type : GetRequestTypes()) {
        const core::Json Entries = RequestQueuesByName.at(core::StringId::FromText(Type->Name))->EntriesJson();
        for (const core::Json& Fields : Entries.Elements()) {
            Waiting.PushBack(core::Json{{"request", Type->Name}, {"fields", Fields}});
        }
    }
    return Waiting;
}

core::Result<core::Json> World::ReadMessagesJson(std::string_view TypeName) const {
    const auto Found = MessageQueuesByName.find(core::StringId::FromText(TypeName));
    if (Found == MessageQueuesByName.end()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Unknown message type '{}'", TypeName));
    }
    return Found->second->EntriesJson();
}

std::vector<const core::TypeDescriptor*> World::GetMessageTypes() const {
    return SortedDescriptors(MessageQueuesByName);
}

void World::ClearMessages() noexcept {
    for (const auto& [Name, Queue] : MessageQueuesByName) {
        Queue->Clear();
    }
}

std::vector<World::UntakenRequests> World::EndRequestTick() {
    std::vector<UntakenRequests> Dropped;
    for (const auto& [Name, Queue] : RequestQueuesByName) {
        if (Queue->CarriedCount > 0) {
            Dropped.push_back(UntakenRequests{.TypeName = Queue->Descriptor->Name, .Count = Queue->CarriedCount});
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
    if (PendingCommands.PendingDespawns.empty() && PendingCommands.PendingPrefabSpawns.empty() &&
        PendingCommands.PendingComponentEdits.empty()) {
        return;
    }
    PLANA_PROFILE_SCOPE("World::ApplyCommands");
    const bool SpawnsPrefabs = !PendingCommands.PendingPrefabSpawns.empty();
    while (!PendingCommands.PendingPrefabSpawns.empty()) {
        std::vector<PendingPrefabSpawn> Spawns;
        Spawns.swap(PendingCommands.PendingPrefabSpawns);
        for (const PendingPrefabSpawn& Spawn : Spawns) {
            if (const core::Result<void> Spawned = SpawnPrefabNow(*this, Spawn); !Spawned) {
                PLANA_LOG_ERROR("Prefab spawn refused, nothing spawned: {}", Spawned.error().Message);
                continue;
            }
            const EntityId Root = FindEntityByUuid(Spawn.RootUuid);
            (void)AddOrReplaceComponent<RuntimeSpawnedComponent>(Root);
            for (const core::Uuid& Member : ListPrefabInstanceMembers(*this, Root)) {
                if (const EntityId MemberEntity = FindEntityByUuid(Member); MemberEntity.IsValid()) {
                    (void)AddOrReplaceComponent<RuntimeSpawnedComponent>(MemberEntity);
                }
            }
        }
    }
    ApplyComponentEdits();
    while (!PendingCommands.PendingDespawns.empty()) {
        std::vector<EntityId> Batch;
        Batch.swap(PendingCommands.PendingDespawns);

        std::ranges::sort(Batch);
        const auto UniqueSubrange = std::ranges::unique(Batch);
        Batch.erase(UniqueSubrange.begin(), UniqueSubrange.end());
        std::erase_if(Batch, [this](EntityId Entity) {
            return !IsAlive(Entity);
        });
        AppendDescendants(Batch);
        for (const EntityId Entity : Batch) {
            if (IsAlive(Entity)) {
                DespawnSingle(Entity);
            }
        }
    }
    if (SpawnsPrefabs) {
        SyncTransforms();
    }
}

void World::ApplyComponentEdits() {
    using Edit = Commands::PendingComponentEdit;
    std::vector<Edit> Edits;
    Edits.swap(PendingCommands.PendingComponentEdits);

    std::unordered_map<u64, usize> GroupByEntity;
    std::vector<std::vector<const Edit*>> Groups;
    for (const Edit& Entry : Edits) {
        const auto [Found, Inserted] = GroupByEntity.try_emplace(Entry.Entity.Pack64(), Groups.size());
        if (Inserted) {
            Groups.emplace_back();
        }
        Groups[Found->second].push_back(&Entry);
    }

    for (const auto& Group : Groups) {
        const EntityId Entity = Group.front()->Entity;
        if (!IsAlive(Entity)) {
            continue;
        }
        auto Held = GetComponentNames(Entity);
        for (const Edit* Entry : Group) {
            if (Entry->Adds) {
                Held.insert(Entry->Type->Name);
            } else {
                Held.erase(Entry->Type->Name);
            }
        }
        const std::string Errors = CheckComponentRules(Held);
        if (!Errors.empty()) {
            PLANA_LOG_ERROR(
                "Component edits on entity {} refused, nothing changed: {}",
                GetUuid(Entity).ToString(),
                Errors
            );
            PLANA_ASSERT(false, "Commands::Insert/Remove broke the component rules: {}", Errors);
            continue;
        }
        for (const Edit* Entry : Group) {
            Entry->Apply(*this);
        }
    }
}

core::Result<void> World::CheckComponentsRemovable(std::span<const std::string> ComponentNames) const {
    for (const std::string& ComponentName : ComponentNames) {
        const IComponentPool* Pool = FindPoolByName(ComponentName);
        if (Pool == nullptr) {
            return core::Fail(core::ErrorCode::NotFound, std::format("unknown component type '{}'", ComponentName));
        }
        if (Pool->HasWriteOwner()) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("{} is engine state only its module adds or removes", ComponentName)
            );
        }
    }
    return {};
}

std::optional<usize> World::FindPoolIndex(std::string_view Name) const noexcept {
    const auto Found = PoolsByName.find(core::StringId::FromText(Name));
    if (Found == PoolsByName.end()) {
        return std::nullopt;
    }
    return Found->second;
}

const IComponentPool* World::FindPoolByName(std::string_view ComponentName) const noexcept {
    const auto Index = FindPoolIndex(ComponentName);
    return Index ? Pools[*Index].get() : nullptr;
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

std::vector<const IComponentPool*> World::GetEntityComponentPools(EntityId Entity) const {
    std::vector<const IComponentPool*> Result;
    if (!IsAlive(Entity)) {
        return Result;
    }
    for (const auto& Pool : Pools) {
        if (Pool->Contains(Entity)) {
            Result.push_back(Pool.get());
        }
    }
    std::ranges::sort(Result, {}, [](const IComponentPool* Pool) -> std::string_view {
        return Pool->GetTypeDescriptor().Name;
    });
    return Result;
}

void World::CloneRegisteredComponentsTo(World& Target) const {
    if (&Target == this) {
        return;
    }
    const auto TargetPoolIndex = [this, &Target](usize SourcePool) {
        const IComponentPool& Source = *Pools[SourcePool];
        const auto Found = Target.PoolsByName.find(core::StringId::FromText(Source.GetTypeDescriptor().Name));
        const bool SameType =
            Found != Target.PoolsByName.end() && Target.Pools[Found->second]->GetCppType() == Source.GetCppType();
        return SameType ? std::optional<usize>{Found->second} : std::nullopt;
    };
    for (const auto& Pool : Pools) {
        const std::string& Name = Pool->GetTypeDescriptor().Name;
        if (Target.FindPoolByName(Name) != nullptr) {
            continue;
        }
        std::unique_ptr<IComponentPool> Cloned = Pool->CloneEmpty();
        if (!Cloned) {
            continue;
        }
        const usize PoolIndex = Target.Pools.size();
        Target.Pools.push_back(std::move(Cloned));
        Target.PoolsByName.emplace(core::StringId::FromText(Name), PoolIndex);
        Target.RuntimeFollowers.emplace_back();
    }
    for (usize InputPool = 0; InputPool < RuntimeFollowers.size(); ++InputPool) {
        const std::optional<usize> TargetInput = TargetPoolIndex(InputPool);
        for (const usize RuntimePool : RuntimeFollowers[InputPool]) {
            const std::optional<usize> TargetRuntime = TargetPoolIndex(RuntimePool);
            if (!TargetInput || !TargetRuntime) {
                continue;
            }
            const std::vector<usize>& Followers = Target.RuntimeFollowers[*TargetInput];
            if (std::ranges::find(Followers, *TargetRuntime) == Followers.end()) {
                Target.AddRuntimeFollower(*TargetInput, *TargetRuntime);
            }
        }
    }
}

core::Json World::SerializeEntity(EntityId Entity, core::FieldFilter Filter) const {
    if (!IsAlive(Entity)) {
        return core::Json{};
    }

    core::Json ComponentsObject = core::Json::MakeObject();
    for (const IComponentPool* Pool : GetEntityComponentPools(Entity)) {
        const core::TypeDescriptor& Description = Pool->GetTypeDescriptor();
        if (Description.Name == "Name" || (Description.RuntimeOnly && Filter == core::FieldFilter::Saved)) {
            continue;
        }
        core::Json ComponentJson;
        if (Pool->SerializeEntityJson(Entity, ComponentJson, Filter)) {
            ComponentsObject[Description.Name] = std::move(ComponentJson);
        }
    }

    const auto* EntityName = TryGet<NameComponent>(Entity);
    return core::Json{
        {"uuid", Slots[Entity.Index].Id.ToString()},
        {"name", EntityName != nullptr ? EntityName->Name : std::string{}},
        {"components", std::move(ComponentsObject)},
    };
}

core::Result<usize> World::ResolvePatchPool(std::string_view Name, PatchTarget Target) const {
    const auto Index = FindPoolIndex(Name);
    if (Target == PatchTarget::EngineState) {
        if (!Index || !Pools[*Index]->HasWriteOwner()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not engine state", Name));
        }
    } else {
        if (!Index) {
            return core::Fail(core::ErrorCode::NotFound, std::format("unknown component type '{}'", Name));
        }
        if (Pools[*Index]->HasWriteOwner()) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "{} is engine state only its module changes; send that module a request instead "
                    "(world_send_request)",
                    Name
                )
            );
        }
    }
    return *Index;
}

core::Result<void> World::ValidateEntityComponentsJson(
    EntityId Entity,
    const core::Json& ComponentsJson,
    core::FieldFilter Filter
) const {
    if (Entity.IsValid() && !IsAlive(Entity)) {
        return core::Fail(core::ErrorCode::NotFound, "target entity is not alive");
    }
    if (!ComponentsJson.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "'components' must be a JSON object");
    }

    for (const auto& [ComponentName, ComponentPayload] : ComponentsJson.Members()) {
        const auto Index = ResolvePatchPool(ComponentName, PatchTarget::Authored);
        if (!Index) {
            return core::Fail(Index.error());
        }
        if (auto Valid = Pools[*Index]->ValidatePatchJson(Entity, ComponentPayload, Filter); !Valid) {
            return Valid;
        }
    }
    return {};
}

core::Result<void> World::ApplyEntityComponentsJson(
    EntityId Entity,
    const core::Json& ComponentsJson,
    core::FieldFilter Filter
) {
    return PatchComponents(Entity, ComponentsJson, Filter, PatchTarget::Authored);
}

core::Result<void> World::RestoreEngineStateJson(
    const runtime::RuntimeWriteKey&,
    EntityId Entity,
    const core::Json& ComponentsJson
) {
    return PatchComponents(Entity, ComponentsJson, core::FieldFilter::All, PatchTarget::EngineState);
}

core::Result<void> World::PatchComponents(
    EntityId Entity,
    const core::Json& ComponentsJson,
    core::FieldFilter Filter,
    PatchTarget Target
) {
    if (!IsAlive(Entity)) {
        return core::Fail(core::ErrorCode::NotFound, "target entity is not alive");
    }
    const bool Restore = Target == PatchTarget::EngineState;
    if (!ComponentsJson.IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            Restore ? "engine state must be a JSON object" : "'components' must be a JSON object"
        );
    }

    struct PendingPatch {
        usize Index;
        std::function<void()> Commit;
    };
    std::vector<PendingPatch> Pending;
    const bool Batch = ComponentsJson.Size() > 1;
    if (Batch) {
        Pending.reserve(ComponentsJson.Size());
    }
    for (const auto& [Name, Payload] : ComponentsJson.Members()) {
        const auto Index = ResolvePatchPool(Name, Target);
        if (!Index) {
            return core::Fail(Index.error());
        }
        auto* Deferred = Batch ? &Pending.emplace_back(*Index).Commit : nullptr;
        if (auto Patched = Pools[*Index]->PatchJson(Entity, Payload, Filter, Deferred); !Patched) {
            return Patched;
        }
        if (!Batch && !Restore) {
            MatchRuntimeFollowers(*Index, Entity);
        }
    }
    for (auto& Patch : Pending) {
        Patch.Commit();
        if (!Restore) {
            MatchRuntimeFollowers(Patch.Index, Entity);
        }
    }
    if (Restore) {
        TransformCache->Invalidate();
    } else {
        MatchGlobalTransform(Entity);
    }
    return {};
}

core::Result<void> World::RemoveEntityComponentsByName(
    EntityId Entity,
    const std::vector<std::string>& ComponentNames
) {
    if (!IsAlive(Entity)) {
        return core::Fail(core::ErrorCode::NotFound, "target entity is not alive");
    }

    if (core::Result<void> Removable = CheckComponentsRemovable(ComponentNames); !Removable) {
        return Removable;
    }
    for (const std::string& ComponentName : ComponentNames) {
        const usize Pool = PoolsByName.at(core::StringId::FromText(ComponentName));
        (void)Pools[Pool]->Remove(Entity);
        MatchRuntimeFollowers(Pool, Entity);
    }
    MatchGlobalTransform(Entity);
    return {};
}

void World::MatchRuntimeFollowers(usize InputPool, EntityId Entity) {
    const bool HasInput = Pools[InputPool]->Contains(Entity);
    for (const usize RuntimePool : RuntimeFollowers[InputPool]) {
        if (HasInput) {
            (void)Pools[RuntimePool]->EmplaceDefault(Entity);
        } else {
            (void)Pools[RuntimePool]->Remove(Entity);
        }
    }
}

void World::AddRuntimeFollower(usize InputPool, usize RuntimePool) {
    RuntimeFollowers[InputPool].push_back(RuntimePool);
    const std::span<const EntityId> Holders = Pools[InputPool]->GetDenseEntities();
    for (const EntityId Entity : std::vector<EntityId>(Holders.begin(), Holders.end())) {
        (void)Pools[RuntimePool]->EmplaceDefault(Entity);
    }
}

void World::MatchGlobalTransform(EntityId Entity) {
    const TransformComponent* Transform = TryGet<TransformComponent>(Entity);
    const bool HasGlobal = Has<GlobalTransformComponent>(Entity);
    if (Transform != nullptr && !HasGlobal) {
        EnsurePool<GlobalTransformComponent>().EmplaceOrReplace(
            Entity,
            GlobalTransformComponent{
                .Position = Transform->Position,
                .Rotation = Transform->Rotation,
                .Scale = Transform->Scale,
                .TeleportSerial = Transform->TeleportSerial,
            }
        );
    } else if (Transform == nullptr && HasGlobal) {
        (void)FindStoragePool<GlobalTransformComponent>()->Remove(Entity);
    }
    const bool HasGlobalVisibility = Has<GlobalVisibilityComponent>(Entity);
    if (Transform != nullptr && !HasGlobalVisibility) {
        const auto* OwnVisibility = TryGet<VisibilityComponent>(Entity);
        EnsurePool<GlobalVisibilityComponent>().EmplaceOrReplace(
            Entity,
            GlobalVisibilityComponent{.Visible = OwnVisibility == nullptr || OwnVisibility->Value != Visibility::Hidden}
        );
    } else if (Transform == nullptr && HasGlobalVisibility) {
        (void)FindStoragePool<GlobalVisibilityComponent>()->Remove(Entity);
    }
    MatchRuntimeFollowers(PoolsByName.at(ComponentNameId<GlobalTransformComponent>()), Entity);
}

void World::SyncTransforms() {
    world::SyncTransforms(TransformSyncWorld(*this, WorldWrite));
}

bool World::IsVisible(EntityId Entity) const {
    return IsShown(*this, Entity);
}

core::Result<void> World::ValidateParent(EntityId Entity, const core::Uuid& ParentUuid) const {
    if (!ParentUuid.IsValid()) {
        return {};
    }
    const core::Uuid SelfId = GetUuid(Entity);
    u32 Ancestors = 0;
    for (core::Uuid Walk = ParentUuid; Walk.IsValid();) {
        if (SelfId.IsValid() && Walk == SelfId) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                "ChildOf.parent would make the entity its own ancestor (cycle)"
            );
        }
        if (++Ancestors > MaxTransformParentDepth) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "ChildOf chain is deeper than {} levels (World::SyncTransforms stops there)",
                    MaxTransformParentDepth
                )
            );
        }
        const EntityId WalkEntity = FindEntityByUuid(Walk);
        if (!WalkEntity.IsValid()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("ChildOf.parent '{}' is not an alive entity", Walk.ToString())
            );
        }
        const auto* WalkChildOf = TryGet<ChildOfComponent>(WalkEntity);
        Walk = WalkChildOf != nullptr ? WalkChildOf->Parent.Id : core::Uuid{};
    }

    u32 SubtreeHeight = 0;
    if (const auto* ChildOfPool = FindPool<ChildOfComponent>(); ChildOfPool != nullptr && SelfId.IsValid()) {
        const std::span<const EntityId> DenseEntities = ChildOfPool->GetDenseEntities();
        const std::span<const ChildOfComponent> DenseParents = ChildOfPool->GetDenseComponents();
        std::unordered_set<core::Uuid, core::UuidHasher> Level{SelfId};
        while (Ancestors + SubtreeHeight <= MaxTransformParentDepth) {
            std::unordered_set<core::Uuid, core::UuidHasher> Next;
            for (usize Index = 0; Index < DenseEntities.size(); ++Index) {
                if (Level.contains(DenseParents[Index].Parent.Id)) {
                    Next.insert(GetUuid(DenseEntities[Index]));
                }
            }
            if (Next.empty()) {
                break;
            }
            ++SubtreeHeight;
            Level = std::move(Next);
        }
    }
    if (Ancestors + SubtreeHeight > MaxTransformParentDepth) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "ChildOf.parent puts the entity's deepest descendant more than {} levels deep "
                "(World::SyncTransforms stops there)",
                MaxTransformParentDepth
            )
        );
    }
    return {};
}

std::string World::FindRootOnlyComponent(EntityId Entity) const {
    for (const auto& Pool : Pools) {
        if (Pool->GetTypeDescriptor().RootOnly && Pool->Contains(Entity)) {
            return Pool->GetTypeDescriptor().Name;
        }
    }
    return {};
}

std::set<std::string> World::GetComponentNames(EntityId Entity) const {
    std::set<std::string> Held;
    if (Entity.IsValid()) {
        for (const auto& Pool : Pools) {
            if (Pool->Contains(Entity)) {
                Held.insert(Pool->GetTypeDescriptor().Name);
            }
        }
    }
    return Held;
}

std::string World::FindComponentRuleErrors(
    EntityId Entity,
    const core::Json& AddedComponents,
    std::span<const std::string> RemovedComponents
) const {
    auto Held = GetComponentNames(Entity);
    if (AddedComponents.IsObject()) {
        for (const auto& [ComponentName, Payload] : AddedComponents.Members()) {
            (void)Payload;
            Held.insert(ComponentName);
        }
    }
    for (const std::string& Removed : RemovedComponents) {
        Held.erase(Removed);
    }
    return CheckComponentRules(Held);
}

std::string World::CheckComponentRules(const std::set<std::string>& Held) const {
    std::string Missing;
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
    bool Changed = CheckedMembershipRevisions.size() != Pools.size();
    CheckedMembershipRevisions.resize(Pools.size());
    for (usize Index = 0; Index < Pools.size(); ++Index) {
        const u64 Revision = Pools[Index]->GetMembershipRevision();
        if (CheckedMembershipRevisions[Index] != Revision) {
            CheckedMembershipRevisions[Index] = Revision;
            Changed = true;
        }
    }
    return Changed ? FindAllComponentRuleErrors() : std::string{};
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

std::span<const EntityId> World::IterationCandidates(std::span<const IComponentPool* const> IteratedPools) {
    for (const IComponentPool* Pool : IteratedPools) {
        if (Pool == nullptr || Pool->Size() == 0) {
            return {};
        }
    }
    const IComponentPool* Smallest = *std::ranges::min_element(IteratedPools, {}, &IComponentPool::Size);
    return Smallest->GetOrderedEntities();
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
