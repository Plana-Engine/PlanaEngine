#pragma once

#include <map>
#include <optional>
#include <vector>

#include "plana/core/Types.h"
#include "plana/net/NetConnection.h"
#include "plana/net/ReplicatedTypes.h"
#include "plana/net/SharedItem.h"
#include "plana/net/TransformTrack.h"

namespace plana::net {

// A value with its length before it.
[[nodiscard]] FieldBits ReadFieldBits(core::BitReader& Reader);

struct ReceivedField {
    u32 Index = 0;
    FieldBits Value;
    u32 PacketNumber = 0;
    // Not yet in the World.
    bool Waiting = true;
    // Does not fit its field here, so the World keeps what it has.
    bool IsRefused = false;
};

// An item of the other machine as far as it is known here.
struct ReceivedItem {
    std::optional<ItemAnnouncement> Announcement;
    // Its index is one past the last field.
    std::optional<ReceivedField> Owner;
    std::vector<ReceivedField> Fields;
    TransformTrack Track;
    // The entity was found or made here once. When it is missing later, it is not made again.
    bool WasInWorld = false;
    // The other machine despawned it. The rules here see its last values for one tick before it goes.
    bool IsLeaving = false;
    bool ShowedLastValues = false;
};

// What one other machine said about its items. Packets are taken whenever they come, also while a level loads, and
// wait here until the World takes them.
class ReplicationReceiver {
public:
    ReplicationReceiver(const ReplicatedTypes& InTypes, u32 InSceneSerial) noexcept
        : Types(InTypes)
        , SceneSerial(InSceneSerial) {}

    // False means that no machine with the same types wrote it.
    [[nodiscard]] bool Receive(const ReceivedState& State);

    // One tick of this machine has passed.
    void AdvancePlayback() noexcept;
    // The tick of the other machine whose places are shown now.
    [[nodiscard]] f64 GetPlaybackTick() const noexcept {
        return PlaybackTick;
    }

    [[nodiscard]] std::map<u32, ReceivedItem>& GetItems() noexcept {
        return Items;
    }

private:
    struct Entry {
        u32 NetId = 0;
        bool IsRemoval = false;
        std::optional<ItemAnnouncement> Announcement;
        std::vector<ReceivedField> Fields;
    };

    [[nodiscard]] std::vector<Entry> ReadEntries(core::BitReader& Reader, u32 PacketNumber) const;
    void Take(Entry Received, u32 PacketNumber, u64 Tick);
    void TakeField(ReceivedItem& Item, ReceivedField Received, u64 Tick);

    const ReplicatedTypes& Types;
    u32 SceneSerial = 0;
    std::map<u32, ReceivedItem> Items;
    // The packet that ended an item, kept until no earlier packet can come and bring it back.
    std::map<u32, u32> EndedByPacket;
    u64 LatestTick = 0;
    std::optional<u64> FirstTick;
    f64 PlaybackTick = 0.0;
};

}  // namespace plana::net
