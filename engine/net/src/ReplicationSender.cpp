#include "plana/net/ReplicationSender.h"

#include <utility>

#include "plana/core/BinaryCodec.h"
#include "plana/core/Log.h"

namespace plana::net {

namespace {

constexpr u32 MaxPacketsPerSend = 8;
// The bits that say that no further field and no further item follows.
constexpr usize ClosingBits = 2;

}  // namespace

void ReplicationSender::Send(const std::map<u32, SharedItem>& Items, u64 Tick, NetConnection& Connection) {
    PacketsLeft = MaxPacketsPerSend;
    BeginPacket(Tick);
    WriteRemovals();
    const auto SendRange = [&](const auto& First, const auto& Last) {
        for (auto Current = First; Current != Last; ++Current) {
            if (!SendItem(Current->first, Current->second, Tick, Connection)) {
                NextNetId = Current->first;
                return false;
            }
        }
        return true;
    };
    const auto Start = Items.lower_bound(NextNetId);
    if (SendRange(Start, Items.end()) && SendRange(Items.begin(), Start)) {
        EndPacket(Connection);
    }
}

void ReplicationSender::BeginPacket(u64 Tick) {
    Packet.Clear();
    Packet.WriteUnsigned(SceneSerial);
    Packet.WriteUnsigned(Tick);
}

void ReplicationSender::EndItem() {
    if (OpenItem) {
        Packet.WriteBool(false);
        OpenItem.reset();
    }
}

void ReplicationSender::EndPacket(NetConnection& Connection) {
    EndItem();
    Packet.WriteBool(false);
    const u32 PacketNumber = Connection.SendState(Packet.GetBytes());
    if (!Records.empty()) {
        InFlight.emplace(PacketNumber, std::exchange(Records, {}));
    }
}

bool ReplicationSender::HasRoomFor(usize BitCount) const noexcept {
    return Packet.GetBitCount() + BitCount + ClosingBits <= MaxStateBytes * 8u;
}

void ReplicationSender::WriteRemovals() {
    for (auto Removal = RemovalsToSend.begin(); Removal != RemovalsToSend.end();) {
        Header.Clear();
        Header.WriteBool(true);
        Header.WriteUnsigned(*Removal);
        Header.WriteBool(true);
        const FieldBits& Farewell = Farewells.at(*Removal);
        Header.Append(Farewell.Bytes, Farewell.BitCount);
        if (!HasRoomFor(Header.GetBitCount())) {
            return;
        }
        Packet.Append(Header.GetBytes(), Header.GetBitCount());
        Records.push_back(SentRecord{.NetId = *Removal, .Kind = RecordKind::Removal});
        Removal = RemovalsToSend.erase(Removal);
    }
}

void ReplicationSender::ListChanges(u32 NetId, const SharedItem& Item, SentItem& Sent) {
    Changes.clear();
    if (Sent.OwnerVersion != Item.Owner.Version) {
        Changes.push_back(
            ValueToSend{
                .Bits = Item.Owner.Peer == Peer ? &Item.Owner.ForOwner : &Item.Owner.ForOthers,
                .Index = Types.GetFieldCount(),
                .Record = SentRecord{.NetId = NetId, .Kind = RecordKind::Owner, .Version = Item.Owner.Version},
            }
        );
    }
    Sent.Versions.resize(Item.Fields.size());
    for (u32 Slot = 0; Slot < Item.Fields.size(); ++Slot) {
        const SharedField& Field = Item.Fields[Slot];
        const bool PeerDecides =
            Item.Owner.Peer == Peer && Types.GetField(Field.Index).DecidedBy == core::FieldDecider::Owner;
        if (!PeerDecides && Sent.Versions[Slot] != Field.Version) {
            Changes.push_back(
                ValueToSend{
                    .Bits = &Field.Value,
                    .Index = Field.Index,
                    .Record = SentRecord{
                        .NetId = NetId,
                        .Kind = RecordKind::Field,
                        .FieldSlot = Slot,
                        .Version = Field.Version,
                    },
                }
            );
        }
    }
}

bool ReplicationSender::SendItem(u32 NetId, const SharedItem& Item, u64 Tick, NetConnection& Connection) {
    SentItem& Sent = SentItems[NetId];
    ListChanges(NetId, Item, Sent);
    if (Changes.empty()) {
        return true;
    }

    Header.Clear();
    Header.WriteBool(true);
    Header.WriteUnsigned(NetId);
    Header.WriteBool(false);
    Header.WriteBool(!Sent.AnnouncementArrived);
    if (!Sent.AnnouncementArrived) {
        core::BinaryCodec<core::Uuid>::Write(Header, Item.Announcement.Id);
        Header.WriteText(Item.Announcement.Prefab);
        Header.WriteUnsigned(Item.Announcement.Epoch);
    }

    const u32 IndexBits = core::BitsFor(Types.GetFieldCount());
    for (const ValueToSend& Change : Changes) {
        Entry.Clear();
        Entry.WriteBool(true);
        Entry.WriteBits(Change.Index, IndexBits);
        Entry.WriteUnsigned(Change.Bits->BitCount);
        Entry.Append(Change.Bits->Bytes, Change.Bits->BitCount);

        if (!HasRoomFor(Entry.GetBitCount() + (OpenItem ? 0u : Header.GetBitCount()))) {
            EndPacket(Connection);
            --PacketsLeft;
            if (PacketsLeft == 0u) {
                return false;
            }
            BeginPacket(Tick);
            if (!HasRoomFor(Entry.GetBitCount() + Header.GetBitCount())) {
                PLANA_LOG_ERROR(
                    "a value of {} bytes in item {} is not replicated: at most about {} fit into a packet",
                    Change.Bits->Bytes.size(),
                    Item.Announcement.Id.ToString(),
                    MaxStateBytes
                );
                NoteSent(Change.Record, Sent);
                continue;
            }
        }
        if (!OpenItem) {
            Packet.Append(Header.GetBytes(), Header.GetBitCount());
            OpenItem = NetId;
            if (!Sent.AnnouncementArrived) {
                Records.push_back(SentRecord{.NetId = NetId, .Kind = RecordKind::Announcement});
            }
        }
        Packet.Append(Entry.GetBytes(), Entry.GetBitCount());
        Records.push_back(Change.Record);
        NoteSent(Change.Record, Sent);
    }
    EndItem();
    return true;
}

void ReplicationSender::NoteSent(const SentRecord& Record, SentItem& Sent) {
    if (Record.Kind == RecordKind::Owner) {
        Sent.OwnerVersion = Record.Version;
    } else {
        Sent.Versions[Record.FieldSlot] = Record.Version;
    }
}

void ReplicationSender::NoteDelivery(const StateDelivery& Delivery) {
    const auto Found = InFlight.find(Delivery.PacketNumber);
    if (Found == InFlight.end()) {
        return;
    }
    for (const SentRecord& Record : Found->second) {
        if (!Delivery.Arrived) {
            NoteLost(Record);
        } else if (Record.Kind == RecordKind::Removal) {
            Farewells.erase(Record.NetId);
        } else if (Record.Kind == RecordKind::Announcement) {
            if (const auto Item = SentItems.find(Record.NetId); Item != SentItems.end()) {
                Item->second.AnnouncementArrived = true;
            }
        }
    }
    InFlight.erase(Found);
}

void ReplicationSender::NoteLost(const SentRecord& Record) {
    if (Record.Kind == RecordKind::Removal) {
        RemovalsToSend.insert(Record.NetId);
        return;
    }
    const auto Found = SentItems.find(Record.NetId);
    if (Found == SentItems.end()) {
        return;
    }
    SentItem& Sent = Found->second;
    if (Record.Kind == RecordKind::Owner && Sent.OwnerVersion == Record.Version) {
        Sent.OwnerVersion = 0;
    }
    if (Record.Kind == RecordKind::Field && Sent.Versions[Record.FieldSlot] == Record.Version) {
        Sent.Versions[Record.FieldSlot] = 0;
    }
}

void ReplicationSender::Remove(u32 NetId, const FieldBits& Farewell) {
    if (SentItems.erase(NetId) != 0u) {
        Farewells.emplace(NetId, Farewell);
        RemovalsToSend.insert(NetId);
    }
}

}  // namespace plana::net
