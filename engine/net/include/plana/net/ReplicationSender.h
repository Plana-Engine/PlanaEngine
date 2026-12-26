#pragma once

#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Types.h"
#include "plana/net/NetConnection.h"
#include "plana/net/ReplicatedTypes.h"
#include "plana/net/SharedItem.h"

namespace plana::net {

// Tells one other machine about the items of this one. It remembers which version of each field that machine was sent,
// sends what changed since, and sends the newest value again when a packet was lost.
class ReplicationSender {
public:
    ReplicationSender(const ReplicatedTypes& InTypes, u32 InPeer, u32 InSceneSerial) noexcept
        : Types(InTypes)
        , Peer(InPeer)
        , SceneSerial(InSceneSerial) {}

    void Send(const std::map<u32, SharedItem>& Items, u64 Tick, NetConnection& Connection);
    void NoteDelivery(const StateDelivery& Delivery);

    // The entity is gone. Farewell is what WorldReplication::WriteFarewell wrote: the values it ended with.
    void Remove(u32 NetId, const FieldBits& Farewell);
    // The entity lives on, but this machine has nothing more to say about it.
    void Forget(u32 NetId) {
        SentItems.erase(NetId);
    }

private:
    struct SentItem {
        bool AnnouncementArrived = false;
        u32 OwnerVersion = 0;
        // One for each of the item's Fields; 0 was never sent or was lost.
        std::vector<u32> Versions;
    };

    enum class RecordKind : u8 {
        Announcement,
        Owner,
        Field,
        Removal,
    };

    struct SentRecord {
        u32 NetId = 0;
        RecordKind Kind = RecordKind::Announcement;
        u32 FieldSlot = 0;
        u32 Version = 0;
    };

    struct ValueToSend {
        const FieldBits* Bits = nullptr;
        u32 Index = 0;
        SentRecord Record;
    };

    void BeginPacket(u64 Tick);
    void EndItem();
    void EndPacket(NetConnection& Connection);
    [[nodiscard]] bool HasRoomFor(usize BitCount) const noexcept;
    void WriteRemovals();
    void ListChanges(u32 NetId, const SharedItem& Item, SentItem& Sent);
    // False when this send has used up its packets.
    [[nodiscard]] bool SendItem(u32 NetId, const SharedItem& Item, u64 Tick, NetConnection& Connection);
    void NoteSent(const SentRecord& Record, SentItem& Sent);
    void NoteLost(const SentRecord& Record);

    const ReplicatedTypes& Types;
    u32 Peer = 0;
    u32 SceneSerial = 0;
    std::unordered_map<u32, SentItem> SentItems;
    std::set<u32> RemovalsToSend;
    // Of the removals that have not arrived yet.
    std::map<u32, FieldBits> Farewells;
    std::map<u32, std::vector<SentRecord>> InFlight;
    // Where the next send starts, so that every item has its turn when they do not all fit.
    u32 NextNetId = 0;

    core::BitWriter Packet;
    core::BitWriter Header;
    core::BitWriter Entry;
    std::vector<SentRecord> Records;
    std::vector<ValueToSend> Changes;
    std::optional<u32> OpenItem;
    u32 PacketsLeft = 0;
};

}  // namespace plana::net
