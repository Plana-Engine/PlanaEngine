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

// The epoch of an entity that the machine that steers it made itself.
constexpr u32 MakersEpoch = 0;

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
        Field->WasApplied = true;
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
    for (auto& [Number, To] : Peers) {
        if (EntityIsGone) {
            To.Sender.Remove(Found->second);
        } else {
            To.Sender.Forget(Found->second);
        }
    }
    Items.erase(Found->second);
    NetIds.erase(Found);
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
        const bool MadeHere = Handed == HandedOver.end();
        const bool IsNew = Item == nullptr;
        if (IsNew) {
            Item = &AddItem(Source, Entity, Id);
            Item->Owner.Peer = LocalPeer;
            Item->Announcement.Epoch = MadeHere ? MakersEpoch : Handed->second;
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
        for (const core::Uuid& Id : From.Receiver.TakeRemoved()) {
            const world::EntityId Entity = FindReplicated(Target, Id);
            if (Entity.IsValid() && (!Target.IsHost() || GetOwner(Target, Entity) == Number)) {
                Target.Despawn(Entity);
            }
        }
        std::map<u32, ReceivedItem>& Received = From.Receiver.GetItems();
        for (auto Item = Received.begin(); Item != Received.end();) {
            Item = ApplyItem(Target, Number, From, Item->second) ? std::next(Item) : Received.erase(Item);
        }
    }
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
    const world::EntityId Entity = FindOrMake(Target, PeerNumber, Item);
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

world::EntityId WorldReplication::FindOrMake(world::World& Target, u32 PeerNumber, ReceivedItem& Item) {
    if (!Item.Announcement) {
        return world::EntityId{};
    }
    const ItemAnnouncement& Announcement = *Item.Announcement;
    const world::EntityId Known = FindReplicated(Target, Announcement.Id);
    const bool MayMake = !Target.IsHost() || Announcement.Epoch == MakersEpoch;
    if (Known.IsValid() || Item.WasInWorld || Announcement.Prefab.empty() || !MayMake) {
        Item.WasInWorld = Item.WasInWorld || Known.IsValid();
        return Known;
    }
    Item.WasInWorld = true;
    const core::Result<void> Spawned = Target.SpawnFromPeer(
        NetWriteKey{},
        world::PendingPrefabSpawn{
            .Prefab = core::PrefabPath(core::PathText{Announcement.Prefab}),
            .RootUuid = Announcement.Id,
            .Options = {},
        },
        PeerNumber
    );
    if (!Spawned) {
        PLANA_LOG_ERROR("peer {} has an entity that cannot be made here: {}", PeerNumber, Spawned.error().Message);
        return world::EntityId{};
    }
    Item.MadeForPeer = true;
    if (Target.IsHost()) {
        std::vector<core::Uuid> Made =
            world::ListPrefabInstanceMembers(Target, Target.FindEntityByUuid(Announcement.Id));
        Made.push_back(Announcement.Id);
        for (const core::Uuid& Id : Made) {
            if (const world::EntityId Entity = FindReplicated(Target, Id); Entity.IsValid()) {
                HandOver(Entity, AddItem(Target, Entity, Id), PeerNumber, MakersEpoch);
            }
        }
    }
    return FindReplicated(Target, Announcement.Id);
}

void WorldReplication::ApplyOwner(world::World& Target, world::EntityId Entity, ReceivedItem& Item) {
    if (!Item.Announcement || !Item.Owner || !Item.Owner->Waiting) {
        return;
    }
    Item.Owner->Waiting = false;
    core::BitReader Reader(Item.Owner->Value.Bytes);
    const auto OwnerPeer = static_cast<u32>(Reader.ReadUnsigned());
    const auto Epoch = static_cast<u32>(Reader.ReadUnsigned());
    if (OwnerPeer == LocalPeer && Epoch == MakersEpoch) {
        return;
    }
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

void WorldReplication::ApplyFields(
    world::World& Target,
    world::EntityId Entity,
    ReceivedItem& Item,
    OwnerFields FromOwner
) {
    std::vector<ReceivedField*> Values;
    for (ReceivedField& Field : Item.Fields) {
        if (!Field.Waiting) {
            continue;
        }
        const bool IsOwnerField = Types.GetField(Field.Index).DecidedBy == core::FieldDecider::Owner;
        // The machine that made the entity also says how it starts.
        const bool IsStartValue = Item.MadeForPeer && !Field.WasApplied;
        const bool IsTaken = IsOwnerField ? FromOwner == OwnerFields::Taken : !Target.IsHost() || IsStartValue;
        if (IsTaken && !IsOfRemovedComponent(Item, Field.Index) && !Types.GetTransform().Contain(Field.Index)) {
            Values.push_back(&Field);
        } else {
            Field.Waiting = false;
            Field.WasApplied = true;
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
    }
    MarkApplied(Values);
}

void WorldReplication::ApplyResources(world::World& Target, ReceivedItem& Item) const {
    for (ReceivedField& Received : Item.Fields) {
        if (!Received.Waiting) {
            continue;
        }
        Received.Waiting = false;
        const ReplicatedTypes::Field& Field = Types.GetField(Received.Index);
        const ReplicatedTypes::Group& Group = Types.GetGroup(Field.Group);
        for (const world::GameResourceSlot& Slot : Target.GetGameResources()) {
            if (Group.Pool != nullptr || Slot.Descriptor->Name != Group.Name) {
                continue;
            }
            const core::Result<void> Stored =
                Slot.Descriptor->EditCopyThenCommit(Slot.FindToEdit(Target), [&](void* Resource) -> core::Result<void> {
                    if (!ReadChecked(Field, Received.Value, Resource)) {
                        return core::Fail(core::ErrorCode::InvalidData, Field.Descriptor->CppName);
                    }
                    return {};
                });
            if (!Stored) {
                PLANA_LOG_WARN("{}: the host sent a value that does not fit {}", Group.Name, Stored.error().Message);
            }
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
