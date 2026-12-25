#include "plana/net/TransformTrack.h"

#include <algorithm>
#include <utility>

#include "plana/core/Math.h"

namespace plana::net {

namespace {

// A longer silence means that the entity stood still, not that it moved slowly.
constexpr f64 LongestStepTicks = 6.0;

[[nodiscard]] world::TransformComponent Blend(
    const world::TransformComponent& From,
    const world::TransformComponent& To,
    f64 Ratio
) {
    world::TransformComponent Blended = From;
    Blended.Position = From.Position.Translated(To.Position.OffsetFrom(From.Position) * Ratio);
    Blended.Rotation = glm::normalize(glm::slerp(From.Rotation, To.Rotation, static_cast<f32>(Ratio)));
    return Blended;
}

}  // namespace

void TransformTrack::Add(const ReplicatedTypes& Types, u32 Field, const FieldBits& Value, u32 PacketNumber, u64 Tick) {
    const ReplicatedTypes::TransformFields& Fields = Types.GetTransform();
    const Part Which = Field == Fields.Position ? Part::Position
        : Field == Fields.Rotation              ? Part::Rotation
                                                : Part::TeleportSerial;
    u32& Latest = LatestPacket.at(static_cast<usize>(Which));
    if (PacketNumber < Latest) {
        return;
    }
    ReceivedPart Received{.Which = Which, .Tick = Tick};
    core::BitReader Reader(Value.Bytes);
    if (Types.GetField(Field).Descriptor->Replication->Read(&Received.Value, Reader)) {
        Latest = PacketNumber;
        NotYetPlaced.push_back(Received);
    }
}

void TransformTrack::Clear() noexcept {
    NotYetPlaced.clear();
    Places.clear();
    Arrived = true;
}

void TransformTrack::AddPlace(const ReceivedPart& Received, const world::TransformComponent& Current) {
    const f64 Tick = static_cast<f64>(Received.Tick);
    if (Places.empty()) {
        Places.push_back(Place{.Tick = Tick, .Transform = Current});
    } else if (Places.back().Tick < Tick) {
        Place Next = Places.back();
        if (Tick - Next.Tick > LongestStepTicks) {
            Next.Tick = Tick - LongestStepTicks;
            Places.push_back(Next);
        }
        Next.Tick = Tick;
        Places.push_back(Next);
    }
    world::TransformComponent& Target = Places.back().Transform;
    switch (Received.Which) {
        case Part::Position:
            Target.Position = Received.Value.Position;
            break;
        case Part::Rotation:
            Target.Rotation = Received.Value.Rotation;
            break;
        case Part::TeleportSerial:
            Target.TeleportSerial = Received.Value.TeleportSerial;
            break;
    }
    Arrived = false;
}

std::optional<world::TransformComponent> TransformTrack::Follow(f64 Tick, const world::TransformComponent& Current) {
    for (const ReceivedPart& Received : std::exchange(NotYetPlaced, {})) {
        AddPlace(Received, Current);
    }
    if (Arrived) {
        return std::nullopt;
    }
    while (Places.size() > 1u && Places[1].Tick <= Tick) {
        Places.pop_front();
    }
    world::TransformComponent Shown = Places.front().Transform;
    if (Places.size() > 1u) {
        const Place& From = Places[0];
        const Place& To = Places[1];
        if (From.Transform.TeleportSerial == To.Transform.TeleportSerial) {
            Shown =
                Blend(From.Transform, To.Transform, std::clamp((Tick - From.Tick) / (To.Tick - From.Tick), 0.0, 1.0));
        }
    } else {
        Arrived = true;
    }
    Shown.Scale = Current.Scale;
    return Shown == Current ? std::nullopt : std::optional(Shown);
}

}  // namespace plana::net
