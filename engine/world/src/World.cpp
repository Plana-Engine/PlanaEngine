#include "plana/world/World.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <typeindex>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "TransformSync.h"
#include "WorldWriteKey.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/Particles.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/Sound.h"

namespace plana::world {

namespace {

// These go along with an entity that is shared for another reason: a rock that has a place needs no sharing.
[[nodiscard]] bool IsPlacement(const IComponentPool& Pool) noexcept {
    const std::type_index Type = Pool.GetCppType();
    return Type == typeid(TransformComponent) || Type == typeid(ChildOfComponent) ||
        Type == typeid(BoneSocketComponent) || Type == typeid(VisibilityComponent);
}

[[nodiscard]] bool CanMakeEntityShared(const IComponentPool& Pool) {
    const core::TypeDescriptor& Type = Pool.GetTypeDescriptor();
    return !IsPlacement(Pool) && (Type.HasReplicatedField() || Type.MovesEntity);
}

[[nodiscard]] bool MakesEntityShared(const IComponentPool& Pool, EntityId Entity) {
    const core::TypeDescriptor& Type = Pool.GetTypeDescriptor();
    return Type.HasReplicatedField() || Type.MovesEntity(Pool.GetRaw(Entity));
}

}  // namespace

World::World(u64 InRandomSeed)
    : RandomSeed(InRandomSeed) {
    RegisterComponent<NameComponent>();
    RegisterComponent<TagComponent>();
    RegisterComponent<TransformComponent>();
    RegisterComponent<GlobalTransformComponent>();
    RegisterComponent<PreviousGlobalTransformRuntimeComponent>();
    RegisterComponent<ChildOfComponent>();
    RegisterComponent<BoneSocketComponent>();
    RegisterComponent<BoneSocketRuntimeComponent>();
    RegisterComponent<FollowLagComponent>();
    RegisterComponent<FollowLagRuntimeComponent>();
    RegisterComponent<MeshComponent>();
    RegisterComponent<MaterialOverrideComponent>();
    RegisterComponent<VisibilityComponent>();
    RegisterComponent<GlobalVisibilityComponent>();
    RegisterComponent<EnvironmentComponent>();
    RegisterComponent<CameraComponent>();
    RegisterComponent<CameraRuntimeComponent>();
    RegisterComponent<ProjectionComponent>();
    RegisterComponent<ExposureComponent>();
    RegisterComponent<DepthOfFieldComponent>();
    RegisterComponent<DepthOfFieldRuntimeComponent>();
    RegisterComponent<FreeFlyCameraComponent>();
    RegisterComponent<DirectionalLightComponent>();
    RegisterComponent<DirectionalLightRuntimeComponent>();
    RegisterComponent<PointLightComponent>();
    RegisterComponent<SpotLightComponent>();
    RegisterComponent<LightFlickerComponent>();
    RegisterComponent<RectLightComponent>();
    RegisterComponent<DecalComponent>();
    RegisterComponent<SequencePlayerComponent>();
    RegisterComponent<FootstepSoundComponent>();
    RegisterComponent<ReverbZoneComponent>();
    RegisterComponent<AmbientSoundComponent>();
    RegisterComponent<AmbientSoundRuntimeComponent>();
    RegisterComponent<ParticleEffectComponent>();
    RegisterComponent<ParticleEffectRuntimeComponent>();
    RegisterComponent<SequencePlayerRuntimeComponent>();
    RegisterComponent<ReflectionProbeComponent>();
    RegisterComponent<GiVolumeComponent>();
    RegisterComponent<PrefabComponent>();
    RegisterComponent<RuntimeSpawnedComponent>();
    RegisterComponent<ReplicatedComponent>();
    RegisterRequest<SequencePlayRequest>();
    RegisterRequest<SoundPlayRequest>();
    RegisterRequest<ParticleBurstRequest>();
    TransformCache = std::make_unique<TransformSyncCache>(*this);
    SetService(*TransformCache);
}

World::~World() noexcept = default;

bool World::IsSteeredElsewhere(EntityId Entity) const noexcept {
    const auto* const Shared = TryGet<ReplicatedComponent>(Entity);
    return Shared != nullptr && Shared->OwnerPeer != LocalPeer;
}

void World::SetRandomSeed(u64 InSeed) noexcept {
    RandomSeed = InSeed;
}

EntityId World::Spawn(std::string_view Name) {
    return SpawnUnchecked(Name, TakeSeededUuid());
}

EntityId World::SpawnAtRuntime(const runtime::RuntimeWriteKey&, std::string_view Name, core::Uuid Id) {
    const EntityId Entity = SpawnWithUuid(Name, Id);
    if (!Entity.IsValid()) {
        return Entity;
    }
    AddOrReplaceComponent<RuntimeSpawnedComponent>(Entity);
    return Entity;
}

bool World::IsSpawnedAtRuntime(EntityId Entity) const noexcept {
    return TryGet<RuntimeSpawnedComponent>(Entity) != nullptr;
}

core::Uuid World::TakeSeededUuid() {
    const u64 Seed = RandomSeed ^ (static_cast<u64>(LocalPeer) * 0x9E3779B97F4A7C15ULL);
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

void World::Despawn(EntityId Entity) {
    PLANA_ASSERT(
        IterationLockDepth == 0,
        "Despawn cannot be called during World::Each; call "
        "GetCommands().Despawn() instead"
    );
    for (const EntityId Member : CollectWithDescendants(Entity)) {
        DespawnSingle(Member);
    }
}

std::vector<EntityId> World::CollectWithDescendants(EntityId Entity) const {
    if (!IsAlive(Entity)) {
        return {};
    }
    return CollectWithDescendants(std::span(&Entity, 1u));
}

std::vector<EntityId> World::CollectWithDescendants(std::span<const EntityId> Entities) const {
    std::vector<EntityId> Subtrees(Entities.begin(), Entities.end());
    AppendDescendants(Subtrees);
    return Subtrees;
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
        VisitedEntityCount += DenseEntities.size();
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

LastValues World::ReadLastValues(EntityId Entity) const {
    LastValues Last{.Entity = GetUuid(Entity)};
    for (const auto& Pool : Pools) {
        const void* const Component = Pool->GetRaw(Entity);
        if (Component == nullptr) {
            continue;
        }
        for (const core::FieldDescriptor& Field : Pool->GetTypeDescriptor().Fields) {
            if (Field.Replication && Field.Replication->Rule.DecidedBy == core::FieldDecider::Host) {
                Field.Replication->Write(Component, Last.Values.emplace_back(&Field).Bits);
            }
        }
    }
    return Last;
}

void World::DespawnSingle(EntityId Entity) {
    if (KeptLastValues && Has<ReplicatedComponent>(Entity)) {
        KeptLastValues->push_back(ReadLastValues(Entity));
    }
    for (auto& Pool : Pools) {
        Pool->Remove(Entity);
    }
    EntitySlot& Slot = Slots[Entity.Index];
    UuidToEntity.erase(Slot.Id);
    Slot.Release();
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
            Slot.Release();
        }
        Indices.push_back(Index);
    }
    FreeIndices = decltype(FreeIndices)(std::greater<>{}, std::move(Indices));

    UuidToEntity.clear();
    PendingCommands.Clear();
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
    if (!PendingCommands.IsEmpty()) {
        return core::Fail(core::ErrorCode::Refused, "the World has commands waiting; capture between ticks");
    }
    Snapshot Saved;
    for (const auto& [Type, Copy] : ServiceCopies) {
        if (const auto Found = Resources.find(Type); Found != Resources.end()) {
            core::Result<std::shared_ptr<const void>> Captured = Copy.Capture(Found->second.get());
            if (!Captured) {
                return core::Fail(std::move(Captured).error());
            }
            Saved.Services.emplace(Type, *std::move(Captured));
        }
    }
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
        Saved.EventQueues.emplace(Type, Queue->CloneEntries());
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
    PendingCommands.Clear();
    DebugDraws.Clear();
    if (TransformCache != nullptr) {
        TransformCache->Invalidate();
    }
    for (const auto& [Type, Kept] : Saved.Services) {
        const auto Current = Resources.find(Type);
        if (Current == Resources.end()) {
            return core::Fail(core::ErrorCode::Refused, "an engine service of the snapshot is not in the World");
        }
        if (core::Result<void> Restored = ServiceCopies.at(Type).Restore(Current->second.get(), Kept.get());
            !Restored) {
            return Restored;
        }
    }
    return {};
}

bool TuningSlot::IsViewOption(std::string_view Key) const {
    const core::FieldDescriptor* const Field = Descriptor->FindField(Key);
    return Field != nullptr && core::HasFieldFlag(Field->Flags, core::FieldFlags::ViewOption);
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
    TuningWriteStart Start
) {
    const auto Found = std::ranges::find(Tunings, Name, &TuningSlot::Name);
    if (Found == Tunings.end()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("unknown tuning '{}'", Name));
    }
    if (!Values.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' tuning values must be a JSON object", Name));
    }
    if (core::Result<void> Written = Found->Write(Target, Values, Start); !Written) {
        return Written;
    }
    ++Found->Revision;
    return {};
}

}  // namespace

core::Result<void> World::PatchTuning(std::string_view Name, const core::Json& Values) {
    return WriteTuning(*this, Tunings, Name, Values, TuningWriteStart::CurrentValues);
}

core::Result<void> World::ReplaceTuning(std::string_view Name, const core::Json& Values) {
    core::Json Next = Values;
    // How the person looks at the world is not what a file or a recording replaces.
    if (const TuningSlot* const Slot = FindTuning(Name); Slot != nullptr && Next.IsObject()) {
        const core::Json Live = TuningToJson(Name, core::FieldFilter::Saved);
        for (const auto& [Key, Value] : Live.Members()) {
            if (Slot->IsViewOption(Key) && !Next.Contains(Key)) {
                Next[Key] = Value;
            }
        }
    }
    return WriteTuning(*this, Tunings, Name, Next, TuningWriteStart::Defaults);
}

void World::MarkTuningSaved(std::string_view Name) {
    const auto Found = std::ranges::find(Tunings, Name, &TuningSlot::Name);
    if (Found != Tunings.end()) {
        Found->Saved = TuningToJson(Name, core::FieldFilter::InFile);
        Found->FileError.clear();
    }
}

void World::NoteTuningFileError(std::string_view Name, std::string Error) {
    const auto Found = std::ranges::find(Tunings, Name, &TuningSlot::Name);
    if (Found != Tunings.end()) {
        Found->FileError = std::move(Error);
    }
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

void World::WarnAboutOverruledRequests(const IEventQueue& Requests) {
    if (Requests.Size() > 1u) {
        const core::Json Entries = Requests.EntriesJson();
        PLANA_LOG_WARN(
            "{} {}s in one tick; the last one wins: {}",
            Requests.Size(),
            Requests.Descriptor->Name,
            core::ToCompactJsonText(Entries[Entries.Size() - 1u])
        );
    }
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
        if (const usize Count = Queue->WaitedOneTickCount; Count > 0) {
            Dropped.push_back(UntakenRequests{.TypeName = Queue->Descriptor->Name, .Count = Count});
            Queue->DropOldest(Count);
        }
        Queue->WaitedOneTickCount = Queue->Size();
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
    VisitedEntityCount += Entities.size();
    for (usize Index = 0; Index < Entities.size(); ++Index) {
        if (Components[Index].Name == Name && IsAlive(Entities[Index])) {
            if (!BestMatch.IsValid() || Entities[Index] < BestMatch) {
                BestMatch = Entities[Index];
            }
        }
    }
    return BestMatch;
}

std::string World::MakeUniqueName(std::string_view Wanted) const {
    if (!FindEntityByName(Wanted).IsValid()) {
        return std::string(Wanted);
    }
    const usize BeforeNumber = Wanted.find_last_not_of("0123456789");
    const bool Numbered = BeforeNumber != std::string_view::npos && BeforeNumber + 1u < Wanted.size() &&
        BeforeNumber > 0u && Wanted[BeforeNumber] == ' ';
    const std::string_view Base = Numbered ? Wanted.substr(0, BeforeNumber) : Wanted;
    std::string Name;
    for (u32 Number = 2; Name.empty() || FindEntityByName(Name).IsValid(); ++Number) {
        Name = std::format("{} {}", Base, Number);
    }
    return Name;
}

std::vector<EntityId> World::GetAliveEntitiesSorted() const {
    std::vector<EntityId> Result;
    Result.reserve(AliveCount);
    VisitedEntityCount += Slots.size();
    for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
        const EntitySlot& Slot = Slots[Index];
        if (Slot.Alive) {
            Result.emplace_back(Index, Slot.Generation);
        }
    }
    return Result;
}

CommandTarget Commands::CheckTarget(CommandTarget Target) {
    if (const auto* const Entity = std::get_if<EntityId>(&Target); Entity != nullptr && !Entity->IsValid()) {
        PLANA_LOG_ERROR(
            "Commands: Despawn/Insert/Remove got an invalid EntityId and does nothing. World::Resolve finds no entity "
            "for a prefab spawned in this tick: pass the EntityRef itself"
        );
    }
    return Target;
}

EntityId World::FindTarget(const CommandTarget& Target) const noexcept {
    if (const auto* const Ref = std::get_if<EntityRef>(&Target)) {
        return Resolve(*Ref);
    }
    const auto* const Entity = std::get_if<EntityId>(&Target);
    return Entity != nullptr && IsAlive(*Entity) ? *Entity : EntityId{};
}

void World::ApplyCommands() {
    PLANA_ASSERT(IterationLockDepth == 0, "World::ApplyCommands() cannot be called during World::Each");
    if (PendingCommands.IsEmpty()) {
        return;
    }
    PLANA_PROFILE_SCOPE("World::ApplyCommands");
    const bool SpawnsPrefabs = !PendingCommands.PendingPrefabSpawns.empty();
    SpawnPendingPrefabs();
    ApplyComponentEdits();
    DespawnPending();
    if (SpawnsPrefabs) {
        SyncTransforms();
    }
}

core::Result<std::vector<EntityId>> World::SpawnPrefabAtRuntime(const PendingPrefabSpawn& Spawn) {
    if (core::Result<void> Spawned = SpawnPrefabNow(*this, Spawn); !Spawned) {
        return core::Fail(std::move(Spawned).error());
    }
    const EntityId Root = FindEntityByUuid(Spawn.RootUuid);
    std::vector<core::Uuid> Members = ListPrefabInstanceMembers(*this, Root);
    Members.push_back(Spawn.RootUuid);
    std::vector<EntityId> Made;
    for (const core::Uuid& Member : Members) {
        if (const EntityId Entity = FindEntityByUuid(Member); Entity.IsValid()) {
            AddOrReplaceComponent<RuntimeSpawnedComponent>(Entity);
            Made.push_back(Entity);
        }
    }
    return Made;
}

void World::SpawnPendingPrefabs() {
    // A root setter may queue further spawns.
    while (!PendingCommands.PendingPrefabSpawns.empty()) {
        for (const PendingPrefabSpawn& Spawn : std::exchange(PendingCommands.PendingPrefabSpawns, {})) {
            const core::Result<std::vector<EntityId>> Made = SpawnPrefabAtRuntime(Spawn);
            if (!Made) {
                PLANA_LOG_ERROR("Prefab spawn refused, nothing spawned: {}", Made.error().Message);
                continue;
            }
            const bool ComesFromHost = !IsHost() && std::ranges::any_of(*Made, [this](EntityId Entity) {
                return MustBeShared(Entity);
            });
            if (ComesFromHost) {
                std::ranges::for_each(*Made, [this](EntityId Entity) {
                    DespawnSingle(Entity);
                });
            }
        }
    }
}

void World::DespawnPending() {
    std::vector<EntityId> Doomed;
    for (const CommandTarget& Target : std::exchange(PendingCommands.PendingDespawns, {})) {
        const EntityId Entity = FindTarget(Target);
        if (IsLeftToHost(Entity)) {
            Get<ReplicatedComponent>(Entity).DespawnedHere = true;
        } else if (Entity.IsValid()) {
            Doomed.push_back(Entity);
        }
    }
    std::ranges::sort(Doomed);
    const auto Repeated = std::ranges::unique(Doomed);
    Doomed.erase(Repeated.begin(), Repeated.end());
    AppendDescendants(Doomed);
    for (const EntityId Entity : Doomed) {
        DespawnSingle(Entity);
    }
}

void World::ApplyComponentEdits() {
    using Edit = Commands::PendingComponentEdit;
    const std::vector<Edit> Edits = std::exchange(PendingCommands.PendingComponentEdits, {});

    struct EntityEdits {
        EntityId Entity{};
        std::vector<const Edit*> Edits;
    };
    std::unordered_map<u64, usize> GroupByEntity;
    std::vector<EntityEdits> Groups;
    for (const Edit& Entry : Edits) {
        const EntityId Entity = FindTarget(Entry.Target);
        if (!Entity.IsValid() || IsLeftToHost(Entity, Entry)) {
            continue;
        }
        const auto [Found, Inserted] = GroupByEntity.try_emplace(Entity.Pack64(), Groups.size());
        if (Inserted) {
            Groups.push_back(EntityEdits{.Entity = Entity, .Edits = {}});
        }
        Groups[Found->second].Edits.push_back(&Entry);
    }

    for (const auto& [Entity, EntityEntries] : Groups) {
        auto Held = GetComponentNames(Entity);
        for (const Edit* Entry : EntityEntries) {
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
        for (const Edit* Entry : EntityEntries) {
            Entry->Apply(*this, Entity);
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

usize FindOrAssignNameNumber(core::StringId ComponentName) {
    static std::mutex Lock;
    static std::unordered_map<core::StringId, usize, core::StringIdHasher> Numbers;
    const std::scoped_lock Guard(Lock);
    return Numbers.try_emplace(ComponentName, Numbers.size()).first->second;
}

usize World::AddPool(std::unique_ptr<IComponentPool> Pool) {
    const usize PoolIndex = Pools.size();
    const std::string& Name = Pool->GetTypeDescriptor().Name;
    const core::StringId NameId = core::StringId::FromText(Name);
    const bool NameIsNew = PoolsByName.emplace(NameId, PoolIndex).second;
    PLANA_VERIFY(NameIsNew, "component name '{}' is registered under two C++ types: rename one", Name);
    const usize NameNumber = FindOrAssignNameNumber(NameId);
    PoolsByNameNumber.resize(std::max(PoolsByNameNumber.size(), NameNumber + 1));
    PoolsByNameNumber[NameNumber] = {.Type = Pool->GetCppType(), .Index = PoolIndex};
    if (CanMakeEntityShared(*Pool)) {
        SharingPools.push_back(PoolIndex);
    }
    Pools.push_back(std::move(Pool));
    RuntimeFollowers.emplace_back();
    return PoolIndex;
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
    const usize FirstNewPool = Target.Pools.size();
    std::vector<usize> TargetPools;
    TargetPools.reserve(Pools.size());
    for (const auto& Pool : Pools) {
        const usize Existing = Target.PoolIndexOf(
            FindOrAssignNameNumber(core::StringId::FromText(Pool->GetTypeDescriptor().Name)),
            Pool->GetCppType()
        );
        TargetPools.push_back(Existing != NoPool ? Existing : Target.AddPool(Pool->CloneEmpty()));
    }
    for (usize InputPool = 0; InputPool < RuntimeFollowers.size(); ++InputPool) {
        for (const usize RuntimePool : RuntimeFollowers[InputPool]) {
            if (TargetPools[RuntimePool] >= FirstNewPool) {
                Target.AddRuntimeFollower(TargetPools[InputPool], TargetPools[RuntimePool]);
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
        if (std::optional<core::Json> Values = Pool->SerializeEntityJson(Entity, Filter)) {
            ComponentsObject[Description.Name] = *std::move(Values);
        }
    }

    const auto* EntityName = TryGet<NameComponent>(Entity);
    return core::Json{
        {"uuid", Slots[Entity.Index].Id.ToString()},
        {"name", EntityName != nullptr ? EntityName->Name : std::string{}},
        {"components", std::move(ComponentsObject)},
    };
}

void World::ReportMissing(EntityId Entity, std::string_view ComponentName, std::source_location Where) const noexcept {
    std::string Message;
    if (!Entity.IsValid()) {
        Message =
            std::format("{} was asked of no entity: the Find or reference it came from found nothing", ComponentName);
    } else if (!IsAlive(Entity)) {
        Message = std::format("{} was asked of an entity that is gone ({:#x})", ComponentName, Entity.Pack64());
    } else {
        const auto* const Name = TryGet<NameComponent>(Entity);
        Message = std::format(
            "entity '{}' ({}) has no {}",
            Name != nullptr ? Name->Name : std::string{},
            Slots[Entity.Index].Id.ToString(),
            ComponentName
        );
    }
    if (core::ReportAssertionFailure("the entity has the component", Message, Where) == core::AssertionAction::Abort) {
        PLANA_DEBUG_BREAK();
        std::abort();
    }
}

void World::FailMissing(EntityId Entity, std::string_view ComponentName, std::source_location Where) const noexcept {
    ReportMissing(Entity, ComponentName, Where);
    std::abort();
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

    struct CheckedPatch {
        usize Pool;
        std::function<void()> Write;
    };
    std::vector<CheckedPatch> Patches;
    Patches.reserve(ComponentsJson.Size());
    for (const auto& [Name, Payload] : ComponentsJson.Members()) {
        const auto Index = ResolvePatchPool(Name, Target);
        if (!Index) {
            return core::Fail(Index.error());
        }
        core::Result<std::function<void()>> Write = Pools[*Index]->MakePatchWriter(Entity, Payload, Filter);
        if (!Write) {
            return core::Fail(std::move(Write).error());
        }
        Patches.push_back(CheckedPatch{.Pool = *Index, .Write = *std::move(Write)});
    }
    for (const CheckedPatch& Patch : Patches) {
        Patch.Write();
        if (!Restore) {
            MatchRuntimeFollowers(Patch.Pool, Entity);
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
        Pools[Pool]->Remove(Entity);
        MatchRuntimeFollowers(Pool, Entity);
    }
    MatchGlobalTransform(Entity);
    return {};
}

bool World::EditFromPeer(
    const net::NetWriteKey&,
    EntityId Entity,
    const IComponentPool& Pool,
    const std::function<bool(void*)>& Edit
) {
    const std::optional<usize> Index = FindPoolIndex(Pool.GetTypeDescriptor().Name);
    if (!Index || !IsAlive(Entity) || (Pool.HasWriteOwner() && !Pool.Contains(Entity))) {
        return false;
    }
    if (!Pools[*Index]->EditRaw(Entity, Edit)) {
        return false;
    }
    MatchRuntimeFollowers(*Index, Entity);
    if (Pool.GetCppType() == typeid(TransformComponent)) {
        MatchGlobalTransform(Entity);
    }
    return true;
}

void World::RemoveFromPeer(const net::NetWriteKey&, EntityId Entity, const IComponentPool& Pool) {
    const std::optional<usize> Index = FindPoolIndex(Pool.GetTypeDescriptor().Name);
    if (!Index || !IsAlive(Entity)) {
        return;
    }
    Pools[*Index]->Remove(Entity);
    MatchRuntimeFollowers(*Index, Entity);
    if (Pool.GetCppType() == typeid(TransformComponent)) {
        MatchGlobalTransform(Entity);
    }
}

core::Result<void> World::SpawnFromPeer(const net::NetWriteKey&, const PendingPrefabSpawn& Spawn) {
    if (core::Result<std::vector<EntityId>> Made = SpawnPrefabAtRuntime(Spawn); !Made) {
        return core::Fail(std::move(Made).error());
    }
    return {};
}

bool World::MustBeShared(EntityId Entity) const {
    return Has<ReplicatedComponent>(Entity) || std::ranges::any_of(SharingPools, [&](usize Index) {
               return Pools[Index]->Contains(Entity) && MakesEntityShared(*Pools[Index], Entity);
           });
}

void World::ShareWithPeers(const net::NetWriteKey&, EntityId Entity) {
    // The others can only make a spawned prefab from its root.
    while (IsAlive(Entity) && !Has<ReplicatedComponent>(Entity)) {
        AddOrReplaceComponent<ReplicatedComponent>(Entity);
        const auto* const Link = TryGet<ChildOfComponent>(Entity);
        const EntityId Parent = Link != nullptr ? Resolve(Link->Parent) : EntityId{};
        if (!IsSpawnedAtRuntime(Entity) || !IsSpawnedAtRuntime(Parent)) {
            return;
        }
        Entity = Parent;
    }
}

void World::ShareAllWithPeers(const net::NetWriteKey& Key) {
    for (const usize Index : SharingPools) {
        for (const EntityId Entity : Pools[Index]->GetDenseEntities()) {
            if (!Has<ReplicatedComponent>(Entity) && MakesEntityShared(*Pools[Index], Entity)) {
                ShareWithPeers(Key, Entity);
            }
        }
    }
}

void World::KeepLastValues(const net::NetWriteKey&) {
    KeptLastValues.emplace();
}

std::vector<LastValues> World::TakeLastValues(const net::NetWriteKey&) {
    return std::exchange(KeptLastValues, std::nullopt).value_or(std::vector<LastValues>{});
}

bool World::IsLeftToHost(EntityId Entity) const noexcept {
    return !IsHost() && Has<ReplicatedComponent>(Entity);
}

bool World::IsLeftToHost(EntityId Entity, const Commands::PendingComponentEdit& Edit) const {
    const IComponentPool* const Pool = FindPoolByName(Edit.Type->Name);
    return IsLeftToHost(Entity) && Edit.Type->HasReplicatedField() && Pool != nullptr &&
        Pool->Contains(Entity) != Edit.Adds;
}

void World::MatchRuntimeFollowers(usize InputPool, EntityId Entity) {
    const bool HasInput = Pools[InputPool]->Contains(Entity);
    for (const usize RuntimePool : RuntimeFollowers[InputPool]) {
        if (HasInput) {
            Pools[RuntimePool]->AddDefaultIfMissing(Entity);
        } else {
            Pools[RuntimePool]->Remove(Entity);
        }
    }
}

void World::AddRuntimeFollower(usize InputPool, usize RuntimePool) {
    RuntimeFollowers[InputPool].push_back(RuntimePool);
    const std::span<const EntityId> Holders = Pools[InputPool]->GetDenseEntities();
    for (const EntityId Entity : std::vector<EntityId>(Holders.begin(), Holders.end())) {
        Pools[RuntimePool]->AddDefaultIfMissing(Entity);
    }
}

void World::MatchGlobalTransform(EntityId Entity) {
    if (const TransformComponent* Transform = TryGet<TransformComponent>(Entity); Transform == nullptr) {
        EnsurePool<GlobalTransformComponent>().Remove(Entity);
        EnsurePool<GlobalVisibilityComponent>().Remove(Entity);
    } else {
        if (!Has<GlobalTransformComponent>(Entity)) {
            EnsurePool<GlobalTransformComponent>().EmplaceOrReplace(
                Entity,
                GlobalTransformComponent{
                    .Position = Transform->Position,
                    .Rotation = Transform->Rotation,
                    .Scale = Transform->Scale,
                    .TeleportSerial = Transform->TeleportSerial,
                }
            );
        }
        if (!Has<GlobalVisibilityComponent>(Entity)) {
            const auto* Own = TryGet<VisibilityComponent>(Entity);
            EnsurePool<GlobalVisibilityComponent>().EmplaceOrReplace(
                Entity,
                GlobalVisibilityComponent{.Visible = Own == nullptr || Own->Value != Visibility::Hidden}
            );
        }
    }
    MatchRuntimeFollowers(PoolIndexOfType<GlobalTransformComponent>(), Entity);
}

void World::SyncTransforms() {
    world::SyncTransforms(TransformSyncWorld(*this, WorldWrite));
}

core::Result<void> World::ValidateParent(EntityId Entity, const core::Uuid& ParentUuid) const {
    if (!ParentUuid.IsValid()) {
        return {};
    }
    const core::Result<u32> Ancestors = CountAncestors(Entity, ParentUuid);
    if (!Ancestors) {
        return core::Fail(Ancestors.error());
    }
    return CheckDepth(*Ancestors, MeasureSubtreeHeight(Entity));
}

core::Result<void> World::ValidateParentOfNewEntity(const core::Uuid& ParentUuid, u32 SubtreeHeight) const {
    const core::Result<u32> Ancestors = CountAncestors(EntityId{}, ParentUuid);
    return Ancestors ? CheckDepth(*Ancestors, SubtreeHeight) : core::Fail(Ancestors.error());
}

core::Result<void> World::CheckDepth(u32 Ancestors, u32 SubtreeHeight) {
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

core::Result<u32> World::CountAncestors(EntityId Entity, const core::Uuid& ParentUuid) const {
    const core::Uuid SelfId = GetUuid(Entity);
    u32 Ancestors = 0;
    core::Uuid Current = ParentUuid;
    while (Current.IsValid()) {
        if (Current == SelfId) {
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
        const EntityId Ancestor = FindEntityByUuid(Current);
        if (!Ancestor.IsValid()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("ChildOf.parent '{}' is not an alive entity", Current.ToString())
            );
        }
        const auto* const Next = TryGet<ChildOfComponent>(Ancestor);
        Current = Next != nullptr ? Next->Parent.Id : core::Uuid{};
    }
    return Ancestors;
}

u32 World::MeasureSubtreeHeight(EntityId Entity) const {
    const auto* const ChildOfPool = FindPool<ChildOfComponent>();
    if (!IsAlive(Entity) || ChildOfPool == nullptr) {
        return 0;
    }
    const std::span<const EntityId> Children = ChildOfPool->GetDenseEntities();
    const std::span<const ChildOfComponent> Links = ChildOfPool->GetDenseComponents();
    std::unordered_set<core::Uuid, core::UuidHasher> Level{GetUuid(Entity)};
    u32 Height = 0;
    while (Height <= MaxTransformParentDepth) {
        std::unordered_set<core::Uuid, core::UuidHasher> NextLevel;
        VisitedEntityCount += Children.size();
        for (usize Index = 0; Index < Children.size(); ++Index) {
            if (Level.contains(Links[Index].Parent.Id)) {
                NextLevel.insert(GetUuid(Children[Index]));
            }
        }
        if (NextLevel.empty()) {
            break;
        }
        ++Height;
        Level = std::move(NextLevel);
    }
    return Height;
}

std::string World::FindRootOnlyComponent(EntityId Entity) const {
    for (const auto& Pool : Pools) {
        if (Pool->GetTypeDescriptor().RootOnly && Pool->Contains(Entity)) {
            return Pool->GetTypeDescriptor().Name;
        }
    }
    return {};
}

std::string World::FindRootOnlyComponent(const core::Json& Components) const {
    for (const auto& [ComponentName, Fields] : Components.Members()) {
        const IComponentPool* const Pool = FindPoolByName(ComponentName);
        if (Pool != nullptr && Pool->GetTypeDescriptor().RootOnly) {
            return ComponentName;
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
        for (const std::string& ComponentName : AddedComponents.Members() | std::views::keys) {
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

std::string World::RecheckComponentRules() {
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
        {"random_seed", RandomSeed},
        {"local_peer", LocalPeer},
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
