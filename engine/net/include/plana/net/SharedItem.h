#pragma once

#include <span>
#include <string>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::net {

// The value of a field in the form it travels in.
struct FieldBits {
    std::vector<u8> Bytes;
    usize BitCount = 0;

    [[nodiscard]] static FieldBits CopyOf(const core::BitWriter& Writer) {
        const std::span<const u8> Written = Writer.GetBytes();
        return FieldBits{.Bytes = {Written.begin(), Written.end()}, .BitCount = Writer.GetBitCount()};
    }

    bool operator==(const FieldBits&) const = default;
};

struct SharedField {
    u32 Index = 0;
    FieldBits Value;
    // Grows with every change, so a sender knows what the other side has not heard.
    u32 Version = 1;
};

// Who steers an entity, as a field that every item has besides those of its components. The new owner also gets the
// values it takes over from.
struct SharedOwner {
    u32 Peer = 0;
    // Counts the changes of owner. What an earlier owner still has under way does not count any more.
    u32 Epoch = 0;
    FieldBits ForOwner;
    FieldBits ForOthers;
    u32 Version = 1;
};

// How a machine learns which entity an item is, or that it has to make it.
struct ItemAnnouncement {
    // Invalid for the item that holds the game resources.
    core::Uuid Id{};
    // Empty for an entity that comes with the scene or with another entity's prefab.
    std::string Prefab;
    u32 Epoch = 0;
};

// An entity as this machine tells the others about it, or the game resources. All connections share it.
struct SharedItem {
    ItemAnnouncement Announcement;
    SharedOwner Owner;
    std::vector<SharedField> Fields;
    u32 TeleportSerial = 0;
    bool Seen = true;
};

}  // namespace plana::net
