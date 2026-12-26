#include "plana/net/WorldReplication.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <string>
#include <typeinfo>
#include <utility>

#include "NetWriteKey.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/net/ReplicationReceiver.h"
#include "plana/net/ReplicationSender.h"
#include "plana/net/SharedItem.h"
#include "plana/world/Components.h"
#include "plana/world/Replication.h"

namespace plana::net {

namespace {

// Reads a value that came from another machine into Instance, and checks it as a value from a file is checked.
[[nodiscard]] bool ReadChecked(const ReplicatedTypes::Field& Field, const FieldBits& Value, void* Instance) {
    core::BitReader Reader(Value.Bytes);
    if (!Field.Replication->Read(Instance, Reader)) {
        return false;
    }
    const core::FieldDescriptor& Checked = *Field.Descriptor;
    return !Checked.HasRange() ||
        core::FieldDescriptor::CheckLimits(
            Checked.Minimum,
            Checked.Maximum,
            Checked.ReadJson(Instance, core::FieldFilter::All)
        )
            .has_value();
}

[[nodiscard]] world::EntityId FindReplicated(const world::World& Source, const core::Uuid& Id) {
    const world::EntityId Entity = Source.FindEntityByUuid(Id);
    return Source.TryGet<world::ReplicatedComponent>(Entity) != nullptr ? Entity : world::EntityId{};
}

[[nodiscard]] std::string PrefabThatMakes(const world::World& Source, world::EntityId Entity) {
    const auto* const Made = Source.TryGet<world::PrefabComponent>(Entity);
    return Made != nullptr && Source.IsSpawnedAtRuntime(Entity) ? Made->Path.GetPath() : std::string{};
}

[[nodiscard]] u32 GetOwner(const world::World& Source, world::EntityId Entity) {
    return Source.Get<world::ReplicatedComponent>(Entity).OwnerPeer;
}

[[nodiscard]] u32 GetTeleportSerial(const world::World& Source, world::EntityId Entity) {
    const auto* const Transform = Source.TryGet<world::TransformComponent>(Entity);
    return Transform != nullptr ? Transform->TeleportSerial : 0u;
}

[[nodiscard]] bool IsPresent(const FieldBits& Presence) noexcept {
    return !Presence.Bytes.empty() && Presence.Bytes.front() != 0u;
}

void MarkApplied(std::span<ReceivedField* const> Values) {
    for (ReceivedField* const Field : Values) {
        Field->Waiting = false;
    }
}

}  // namespace

WorldReplication::WorldReplication(const world::World& Source, u32 InSceneSerial)
    : Types(Source)
    , SceneSerial(InSceneSerial)
    , LocalPeer(Source.GetLocalPeer()) {}

void WorldReplication::AddPeer(u32 Peer) {
    PLANA_ASSERT(Peer != LocalPeer && (LocalPeer == world::HostPeer || Peer == world::HostPeer));
    Peers.erase(Peer);
    Peers.emplace(
        Peer,
        PeerLink{
            .Sender = ReplicationSender(Types, Peer, SceneSerial),
            .Receiver = ReplicationReceiver(Types, SceneSerial),
        }
    );
}

void WorldReplication::RemovePeer(u32 Peer) {
    Peers.erase(Peer);
}

bool WorldReplication::Receive(u32 Peer, const ReceivedState& State) {
    const auto Found = Peers.find(Peer);
    return Found == Peers.end() || Found->second.Receiver.Receive(State);
}

void WorldReplication::NoteDelivery(u32 Peer, const StateDelivery& Delivery) {
    if (const auto Found = Peers.find(Peer); Found != Peers.end()) {
        Found->second.Sender.NoteDelivery(Delivery);
    }
}

std::vector<core::Uuid> WorldReplication::ListReplicated(const world::World& Source) {
    std::vector<core::Uuid> Listed;
    Source.Each<world::ReplicatedComponent>([&](world::EntityId Entity, const world::ReplicatedComponent&) {
        Listed.push_back(Source.GetUuid(Entity));
    });
    return Listed;
}

std::vector<core::Uuid> WorldReplication::FindMissing(
    const world::World& Source,
    std::span<const core::Uuid> Entities
) {
    std::vector<core::Uuid> Missing;
    for (const core::Uuid& Id : Entities) {
        if (!Source.FindEntityByUuid(Id).IsValid()) {
            Missing.push_back(Id);
        }
    }
    return Missing;
}

// What this machine tells the others

SharedItem* WorldReplication::FindItem(const core::Uuid& Id) noexcept {
    const auto Found = NetIds.find(Id);
    return Found != NetIds.end() ? &Items.at(Found->second) : nullptr;
}

SharedItem& WorldReplication::AddItem(const world::World& Source, world::EntityId Entity, const core::Uuid& Id) {
    const u32 NetId = NextNetId++;
    NetIds.emplace(Id, NetId);
    SharedItem& Item = Items[NetId];
    Item.Announcement.Id = Id;
    if (Entity.IsValid()) {
        Item.Announcement.Prefab = PrefabThatMakes(Source, Entity);
    }
    return Item;
}

void WorldReplication::RemoveItem(const core::Uuid& Id, bool EntityIsGone) {
    const auto Found = NetIds.find(Id);
    if (Found == NetIds.end()) {
        return;
    }
    const FieldBits Farewell = EntityIsGone ? WriteFarewell(Items.at(Found->second)) : FieldBits{};
    for (auto& [Number, To] : Peers) {
        if (EntityIsGone) {
            To.Sender.Remove(Found->second, Farewell);
        } else {
            To.Sender.Forget(Found->second);
        }
    }
    Items.erase(Found->second);
    NetIds.erase(Found);
}

FieldBits WorldReplication::WriteFarewell(const SharedItem& Item) {
    // Leaves room in a packet for what comes with it.
    constexpr usize LargestFarewellBits = MaxStateBytes * 4u;
    core::BitWriter Writer;
    const auto Last = std::ranges::find(Ended, Item.Announcement.Id, &world::LastValues::Entity);
    for (u32 Index = 0; Last != Ended.end() && Index < Types.GetFieldCount(); ++Index) {
        const auto Value =
            std::ranges::find(Last->Values, Types.GetField(Index).Descriptor, &world::LastValues::Value::Field);
        if (Value == Last->Values.end()) {
            continue;
        }
        const FieldBits Bits = FieldBits::CopyOf(Value->Bits);
        const auto Told = std::ranges::find(Item.Fields, Index, &SharedField::Index);
        const bool IsNews = Told == Item.Fields.end() || Told->Value != Bits;
        if (IsNews && Writer.GetBitCount() + Bits.BitCount < LargestFarewellBits) {
            Writer.WriteBool(true);
            Writer.WriteBits(Index, core::BitsFor(Types.GetFieldCount()));
            Writer.WriteUnsigned(Bits.BitCount);
            Writer.Append(Bits.Bytes, Bits.BitCount);
        }
    }
    Writer.WriteBool(false);
    return FieldBits::CopyOf(Writer);
}

void WorldReplication::SetField(SharedItem& Item, u32 Index, std::span<const u8> Bytes, usize BitCount) {
    const auto Known = std::ranges::find(Item.Fields, Index, &SharedField::Index);
    if (Known == Item.Fields.end()) {
        Item.Fields.push_back(
            SharedField{.Index = Index, .Value = FieldBits{.Bytes = {Bytes.begin(), Bytes.end()}, .BitCount = BitCount}}
        );
    } else if (Known->Value.BitCount != BitCount || !std::ranges::equal(Known->Value.Bytes, Bytes)) {
        Known->Value.Bytes.assign(Bytes.begin(), Bytes.end());
        Known->Value.BitCount = BitCount;
        ++Known->Version;
    }
}

void WorldReplication::ReadFields(world::EntityId Entity, SharedItem& Item, bool WithOwnerFields) {
    for (const ReplicatedTypes::Group& Group : Types.GetGroups()) {
        if (Group.Pool == nullptr) {
            continue;
        }
        const void* const Component = Group.Pool->GetRaw(Entity);
        const bool WasKnown = std::ranges::contains(Item.Fields, Group.FirstField, &SharedField::Index);
        if (Component == nullptr && !WasKnown) {
            continue;
        }
        for (u32 Index = Group.FirstField; Index < Group.FirstField + Group.FieldCount; ++Index) {
            const ReplicatedTypes::Field& Field = Types.GetField(Index);
            if (Field.DecidedBy == core::FieldDecider::Owner && !WithOwnerFields) {
                continue;
            }
            Scratch.Clear();
            if (Field.Descriptor == nullptr) {
                Scratch.WriteBool(Component != nullptr);
            } else if (Component != nullptr) {
                Field.Replication->Write(Component, Scratch);
            } else {
                continue;
            }
            SetField(Item, Index, Scratch.GetBytes(), Scratch.GetBitCount());
        }
    }
}

void WorldReplication::HandOver(world::EntityId Entity, SharedItem& Item, u32 OwnerPeer, u32 Epoch) {
    ReadFields(Entity, Item, true);
    Item.Owner.Peer = OwnerPeer;
    Item.Owner.Epoch = Epoch;
    ++Item.Owner.Version;

    core::BitWriter Writer;
    Writer.WriteUnsigned(OwnerPeer);
    Writer.WriteUnsigned(Item.Owner.Epoch);
    Item.Owner.ForOthers = FieldBits::CopyOf(Writer);
    for (const SharedField& Field : Item.Fields) {
        if (Types.GetField(Field.Index).DecidedBy == core::FieldDecider::Owner) {
            Writer.WriteBool(true);
            Writer.WriteUnsigned(Field.Index);
            Writer.WriteUnsigned(Field.Value.BitCount);
            Writer.Append(Field.Value.Bytes, Field.Value.BitCount);
        }
    }
    Writer.WriteBool(false);
    Item.Owner.ForOwner = FieldBits::CopyOf(Writer);
}

void WorldReplication::CollectEntity(const world::World& Source, world::EntityId Entity, u32 OwnerPeer) {
    const core::Uuid Id = Source.GetUuid(Entity);
    const u32 TeleportSerial = GetTeleportSerial(Source, Entity);
    SharedItem* Item = FindItem(Id);
    if (Source.IsHost()) {
        const bool IsNew = Item == nullptr;
        if (IsNew) {
            Item = &AddItem(Source, Entity, Id);
        }
        const bool HostMovedIt = OwnerPeer != LocalPeer && Item->TeleportSerial != TeleportSerial;
        if (IsNew || Item->Owner.Peer != OwnerPeer || HostMovedIt) {
            HandOver(Entity, *Item, OwnerPeer, Item->Owner.Epoch + 1u);
        }
        ReadFields(Entity, *Item, OwnerPeer == LocalPeer);
    } else {
        if (OwnerPeer != LocalPeer) {
            return;
        }
        const auto Handed = HandedOver.find(Id);
        if (Handed == HandedOver.end()) {
            return;
        }
        const bool IsNew = Item == nullptr;
        if (IsNew) {
            Item = &AddItem(Source, Entity, Id);
            Item->Owner.Peer = LocalPeer;
            Item->Announcement.Epoch = Handed->second;
        }
        ReadFields(Entity, *Item, true);
    }
    Item->TeleportSerial = TeleportSerial;
    Item->Seen = true;
}

void WorldReplication::CollectResources(const world::World& Source) {
    SharedItem* Item = FindItem(core::Uuid{});
    if (Item == nullptr) {
        Item = &AddItem(Source, world::EntityId{}, core::Uuid{});
    }
    for (const world::GameResourceSlot& Slot : Source.GetGameResources()) {
        const auto Group = std::ranges::find_if(Types.GetGroups(), [&Slot](const ReplicatedTypes::Group& Candidate) {
            return Candidate.Pool == nullptr && Candidate.Name == Slot.Descriptor->Name;
        });
        if (Group == Types.GetGroups().end()) {
            continue;
        }
        const void* const Resource = Slot.Find(Source);
        for (u32 Index = Group->FirstField; Index < Group->FirstField + Group->FieldCount; ++Index) {
            Scratch.Clear();
            Types.GetField(Index).Replication->Write(Resource, Scratch);
            SetField(*Item, Index, Scratch.GetBytes(), Scratch.GetBitCount());
        }
    }
    Item->Seen = true;
}

void WorldReplication::Collect(const world::World& Source) {
    for (auto& [NetId, Item] : Items) {
        Item.Seen = false;
    }
    if (Source.IsHost()) {
        CollectResources(Source);
    }
    Source.Each<world::ReplicatedComponent>([&](world::EntityId Entity, const world::ReplicatedComponent& Shared) {
        CollectEntity(Source, Entity, Shared.OwnerPeer);
    });
    std::vector<core::Uuid> Unseen;
    for (const auto& [NetId, Item] : Items) {
        if (!Item.Seen) {
            Unseen.push_back(Item.Announcement.Id);
        }
    }
    for (const core::Uuid& Id : Unseen) {
        const bool EntityIsGone = !FindReplicated(Source, Id).IsValid();
        RemoveItem(Id, EntityIsGone);
        if (EntityIsGone) {
            HandedOver.erase(Id);
        }
    }
    Ended.clear();
}

void WorldReplication::SendTo(u32 Peer, u64 Tick, NetConnection& Connection) {
    if (const auto Found = Peers.find(Peer); Found != Peers.end()) {
        Found->second.Sender.Send(Items, Tick, Connection);
    }
}

// What the others told this machine

void WorldReplication::ApplyReceived(world::World& Target) {
    for (auto& [Number, From] : Peers) {
        From.Receiver.AdvancePlayback();
        std::erase_if(From.Receiver.GetItems(), [&](auto& Received) {
            return IsGoneNow(Target, Received.second) || !ApplyItem(Target, Number, From, Received.second);
        });
    }
    if (Target.IsHost()) {
        Target.KeepLastValues(NetWriteKey{});
    } else {
        Target.ShareAllWithPeers(NetWriteKey{});
    }
}

bool WorldReplication::IsGoneNow(world::World& Target, ReceivedItem& Item) {
    if (!Item.IsLeaving) {
        return false;
    }
    const world::EntityId Entity =
        Item.Announcement && !Target.IsHost() ? FindReplicated(Target, Item.Announcement->Id) : world::EntityId{};
    if (!Entity.IsValid()) {
        return true;
    }
    // A rule that already despawned it here has seen its end.
    const bool SawEnd =
        std::exchange(Item.ShowedLastValues, true) || Target.Get<world::ReplicatedComponent>(Entity).DespawnedHere;
    if (SawEnd) {
        Target.Despawn(Entity);
    }
    return SawEnd;
}

void WorldReplication::RestoreDecisions(world::World& Target) {
    for (auto& [Number, From] : Peers) {
        std::erase_if(From.Receiver.GetItems(), [&](auto& Received) {
            return !ApplyItem(Target, Number, From, Received.second);
        });
    }
    std::ranges::move(Target.TakeLastValues(NetWriteKey{}), std::back_inserter(Ended));
}

bool WorldReplication::ApplyItem(world::World& Target, u32 PeerNumber, const PeerLink& From, ReceivedItem& Item) {
    if (!Item.Announcement) {
        return true;
    }
    if (!Item.Announcement->Id.IsValid()) {
        if (!Target.IsHost()) {
            ApplyResources(Target, Item);
        }
        return true;
    }
    const world::EntityId Entity = FindOrMake(Target, Item);
    if (!Entity.IsValid()) {
        return true;
    }
    const f64 PlaybackTick = From.Receiver.GetPlaybackTick();
    if (!Target.IsHost()) {
        ApplyOwner(Target, Entity, Item);
        const bool SteeredHere = GetOwner(Target, Entity) == LocalPeer;
        ApplyFields(Target, Entity, Item, SteeredHere ? OwnerFields::Dropped : OwnerFields::Taken);
        if (SteeredHere) {
            Item.Track.Clear();
        } else {
            ApplyTrack(Target, Entity, PlaybackTick, Item);
        }
        return true;
    }
    SharedItem* const Shared = FindItem(Item.Announcement->Id);
    const bool HostMovedIt = Shared != nullptr && Shared->TeleportSerial != GetTeleportSerial(Target, Entity);
    if (Shared == nullptr || HostMovedIt) {
        return true;  // the next Collect hands it over
    }
    if (GetOwner(Target, Entity) != PeerNumber || Shared->Owner.Epoch != Item.Announcement->Epoch) {
        return Shared->Owner.Epoch < Item.Announcement->Epoch;
    }
    PassOn(Item, *Shared);
    ApplyFields(Target, Entity, Item, OwnerFields::Taken);
    ApplyTrack(Target, Entity, PlaybackTick, Item);
    Shared->TeleportSerial = GetTeleportSerial(Target, Entity);
    return true;
}

world::EntityId WorldReplication::FindOrMake(world::World& Target, ReceivedItem& Item) {
    if (!Item.Announcement) {
        return world::EntityId{};
    }
    const ItemAnnouncement& Announcement = *Item.Announcement;
    if (Target.IsHost()) {
        return FindReplicated(Target, Announcement.Id);
    }
    if (!Item.WasInWorld && !Announcement.Prefab.empty() && !Target.FindEntityByUuid(Announcement.Id).IsValid()) {
        const core::Result<void> Spawned = Target.SpawnFromPeer(
            NetWriteKey{},
            world::PendingPrefabSpawn{
                .Prefab = core::PrefabPath(core::PathText{Announcement.Prefab}),
                .RootUuid = Announcement.Id,
                .Options = {},
            }
        );
        if (!Spawned) {
            PLANA_LOG_ERROR("the host has an entity that cannot be made here: {}", Spawned.error().Message);
            Item.WasInWorld = true;
        }
    }
    const world::EntityId Entity = Target.FindEntityByUuid(Announcement.Id);
    if (Entity.IsValid()) {
        Item.WasInWorld = true;
        Target.ShareWithPeers(NetWriteKey{}, Entity);
    }
    return Entity;
}

void WorldReplication::ApplyOwner(world::World& Target, world::EntityId Entity, ReceivedItem& Item) {
    if (!Item.Announcement || !Item.Owner || !Item.Owner->Waiting) {
        return;
    }
    Item.Owner->Waiting = false;
    core::BitReader Reader(Item.Owner->Value.Bytes);
    const auto OwnerPeer = static_cast<u32>(Reader.ReadUnsigned());
    const auto Epoch = static_cast<u32>(Reader.ReadUnsigned());
    const core::Uuid& Id = Item.Announcement->Id;
    Target.Get<world::ReplicatedComponent>(Entity).OwnerPeer = OwnerPeer;
    RemoveItem(Id, false);
    HandedOver.erase(Id);
    if (OwnerPeer != LocalPeer) {
        return;
    }
    HandedOver.emplace(Id, Epoch);
    std::vector<ReceivedField> TakenOver;
    while (Reader.ReadBool()) {
        const auto Index = static_cast<u32>(Reader.ReadUnsigned());
        FieldBits Value = ReadFieldBits(Reader);
        if (Reader.HasFailed() || Index >= Types.GetFieldCount()) {
            return;
        }
        TakenOver.push_back(ReceivedField{.Index = Index, .Value = std::move(Value)});
    }
    std::vector<ReceivedField*> Values;
    Values.reserve(TakenOver.size());
    for (ReceivedField& Field : TakenOver) {
        Values.push_back(&Field);
    }
    ApplyValues(Target, Entity, Values);
}

void WorldReplication::PassOn(const ReceivedItem& Item, SharedItem& Shared) {
    for (const ReceivedField& Field : Item.Fields) {
        if (Field.Waiting && Types.GetField(Field.Index).DecidedBy == core::FieldDecider::Owner) {
            SetField(Shared, Field.Index, Field.Value.Bytes, Field.Value.BitCount);
        }
    }
}

// Packets overtake each other, so a value may come after the news that its component is gone.
bool WorldReplication::IsOfRemovedComponent(const ReceivedItem& Item, u32 Index) const {
    const ReplicatedTypes::Group& Group = Types.GetGroup(Types.GetField(Index).Group);
    const auto Presence = std::ranges::find(Item.Fields, Group.FirstField, &ReceivedField::Index);
    return Group.HasPresence && Index != Group.FirstField && Presence != Item.Fields.end() &&
        !IsPresent(Presence->Value);
}

bool WorldReplication::HoldsValue(const void* Instance, const ReceivedField& Field) {
    Scratch.Clear();
    Types.GetField(Field.Index).Replication->Write(Instance, Scratch);
    return Scratch.GetBitCount() == Field.Value.BitCount && std::ranges::equal(Scratch.GetBytes(), Field.Value.Bytes);
}

bool WorldReplication::DiffersHere(const world::World& Target, world::EntityId Entity, const ReceivedField& Field) {
    if (Field.IsRefused) {
        return false;
    }
    const ReplicatedTypes::Field& Known = Types.GetField(Field.Index);
    const ReplicatedTypes::Group& Group = Types.GetGroup(Known.Group);
    const void* const Component = Target.IsAlive(Entity) ? Group.Pool->GetRaw(Entity) : nullptr;
    if (Known.Descriptor == nullptr) {
        return IsPresent(Field.Value) != (Component != nullptr);
    }
    return Component != nullptr ? !HoldsValue(Component, Field) : Group.HasPresence;
}

void WorldReplication::ApplyFields(
    world::World& Target,
    world::EntityId Entity,
    ReceivedItem& Item,
    OwnerFields FromOwner
) {
    std::vector<ReceivedField*> Values;
    for (ReceivedField& Field : Item.Fields) {
        const bool IsOwnerField = Types.GetField(Field.Index).DecidedBy == core::FieldDecider::Owner;
        const bool IsTaken = (IsOwnerField ? FromOwner == OwnerFields::Taken : !Target.IsHost()) &&
            !IsOfRemovedComponent(Item, Field.Index) && !Types.GetTransform().Contain(Field.Index);
        if (!IsTaken) {
            Field.Waiting = false;
        } else if (Field.Waiting || DiffersHere(Target, Entity, Field)) {
            Values.push_back(&Field);
        }
    }
    ApplyValues(Target, Entity, Values);
}

void WorldReplication::ApplyValues(world::World& Target, world::EntityId Entity, std::vector<ReceivedField*>& Values) {
    std::ranges::sort(Values, {}, &ReceivedField::Index);
    for (auto First = Values.begin(); First != Values.end();) {
        const u32 GroupIndex = Types.GetField((*First)->Index).Group;
        const auto Last = std::find_if(First, Values.end(), [&](const ReceivedField* Field) {
            return Types.GetField(Field->Index).Group != GroupIndex;
        });
        ApplyComponent(Target, Entity, *Types.GetGroup(GroupIndex).Pool, {First, Last});
        First = Last;
    }
}

void WorldReplication::ApplyComponent(
    world::World& Target,
    world::EntityId Entity,
    const world::IComponentPool& Pool,
    std::span<ReceivedField* const> Values
) const {
    if (Types.GetField(Values.front()->Index).Descriptor == nullptr) {
        if (!IsPresent(Values.front()->Value)) {
            Target.RemoveFromPeer(NetWriteKey{}, Entity, Pool);
            MarkApplied(Values);
            return;
        }
    }
    const bool IsParentLink = Pool.GetCppType() == typeid(world::ChildOfComponent);
    bool WaitsForParent = false;
    const bool Stored = Target.EditFromPeer(NetWriteKey{}, Entity, Pool, [&](void* Component) {
        for (const ReceivedField* const Field : Values) {
            const ReplicatedTypes::Field& Known = Types.GetField(Field->Index);
            if (Known.Descriptor != nullptr && !ReadChecked(Known, Field->Value, Component)) {
                return false;
            }
        }
        if (IsParentLink) {
            const auto& Link = *static_cast<const world::ChildOfComponent*>(Component);
            WaitsForParent = !Target.ValidateParent(Entity, Link.Parent.Id).has_value();
        }
        return !WaitsForParent;
    });
    if (WaitsForParent) {
        return;
    }
    if (!Stored) {
        PLANA_LOG_WARN(
            "{} of entity {}: another machine sent values that do not fit; they are ignored",
            Pool.GetTypeDescriptor().Name,
            Target.GetUuid(Entity).ToString()
        );
        for (ReceivedField* const Field : Values) {
            Field->IsRefused = true;
        }
    }
    MarkApplied(Values);
}

void WorldReplication::ApplyResources(world::World& Target, ReceivedItem& Item) {
    for (ReceivedField& Received : Item.Fields) {
        const ReplicatedTypes::Field& Field = Types.GetField(Received.Index);
        const ReplicatedTypes::Group& Group = Types.GetGroup(Field.Group);
        const std::span<const world::GameResourceSlot> Slots = Target.GetGameResources();
        const auto Slot = std::ranges::find_if(Slots, [&Group](const world::GameResourceSlot& Candidate) {
            return Group.Pool == nullptr && Candidate.Descriptor->Name == Group.Name;
        });
        const bool IsKept = !Received.Waiting &&
            (Received.IsRefused || Slot == Slots.end() || HoldsValue(Slot->Find(Target), Received));
        if (IsKept) {
            continue;
        }
        Received.Waiting = false;
        if (Slot == Slots.end()) {
            continue;
        }
        const core::Result<void> Stored =
            Slot->Descriptor->EditCopyThenCommit(Slot->FindToEdit(Target), [&](void* Resource) -> core::Result<void> {
                if (!ReadChecked(Field, Received.Value, Resource)) {
                    return core::Fail(core::ErrorCode::InvalidData, Field.Descriptor->CppName);
                }
                return {};
            });
        if (!Stored) {
            Received.IsRefused = true;
            PLANA_LOG_WARN("{}: the host sent a value that does not fit {}", Group.Name, Stored.error().Message);
        }
    }
}

void WorldReplication::ApplyTrack(
    world::World& Target,
    world::EntityId Entity,
    f64 PlaybackTick,
    ReceivedItem& Item
) const {
    const auto* const Current = std::as_const(Target).TryGet<world::TransformComponent>(Entity);
    if (Current == nullptr) {
        return;
    }
    if (const std::optional<world::TransformComponent> Place = Item.Track.Follow(PlaybackTick, *Current)) {
        Target.Set(Entity, *Place);
    }
}

}  // namespace plana::net
