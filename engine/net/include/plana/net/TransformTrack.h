#pragma once

#include <array>
#include <deque>
#include <optional>
#include <vector>

#include "plana/core/Types.h"
#include "plana/net/ReplicatedTypes.h"
#include "plana/net/SharedItem.h"
#include "plana/world/Components.h"

namespace plana::net {

// How an entity moved on the machine that steers it. The places arrive unevenly, so they are shown a little later, at
// the pace they were made.
class TransformTrack {
public:
    // Takes a field that ReplicatedTypes::GetTransform names, from a packet written at that tick.
    void Add(const ReplicatedTypes& Types, u32 Field, const FieldBits& Value, u32 PacketNumber, u64 Tick);
    void Clear() noexcept;

    // The place at a tick of the sender, where nothing has come yet: Current. Empty when it would not change.
    [[nodiscard]] std::optional<world::TransformComponent> Follow(f64 Tick, const world::TransformComponent& Current);

private:
    enum class Part : u8 {
        Position,
        Rotation,
        TeleportSerial,
    };
    static constexpr usize PartCount = 3;

    struct ReceivedPart {
        Part Which = Part::Position;
        u64 Tick = 0;
        world::TransformComponent Value;
    };

    struct Place {
        f64 Tick = 0.0;
        world::TransformComponent Transform;
    };

    void AddPlace(const ReceivedPart& Received, const world::TransformComponent& Current);

    std::array<u32, PartCount> LatestPacket{};
    std::vector<ReceivedPart> NotYetPlaced;
    std::deque<Place> Places;
    bool Arrived = true;
};

}  // namespace plana::net
