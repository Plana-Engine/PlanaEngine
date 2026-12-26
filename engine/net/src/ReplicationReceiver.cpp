#include "plana/net/ReplicationReceiver.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "plana/core/AssetPath.h"
#include "plana/core/BinaryCodec.h"

namespace plana::net {

namespace {

// How far the shown tick stays behind the newest one: long enough for a lost packet and an uneven network.
constexpr f64 PlaybackDelayTicks = 6.0;
constexpr f64 LargestDriftTicks = 30.0;
constexpr f64 LargestCorrectionPerTick = 0.1;
constexpr f64 CorrectionRate = 0.05;

// NetConnection drops packets that are older than this.
constexpr u32 OldestPacketAge = 256;

[[nodiscard]] ItemAnnouncement ReadAnnouncement(core::BitReader& Reader) {
    ItemAnnouncement Announcement;
    if (!core::BinaryCodec<core::Uuid>::Read(Reader, Announcement.Id)) {
        Reader.Fail();
    }
    Announcement.Prefab = Reader.ReadText(core::MaxBinaryTextLength);
    if (!Announcement.Prefab.empty() && !core::CheckAssetPathForm(core::AssetPathKind::Prefab, Announcement.Prefab)) {
        Reader.Fail();
    }
    Announcement.Epoch = static_cast<u32>(Reader.ReadUnsigned(std::numeric_limits<u32>::max()));
    return Announcement;
}

}  // namespace

FieldBits ReadFieldBits(core::BitReader& Reader) {
    usize Left = Reader.ReadUnsigned(MaxStateBytes * 8u);
    core::BitWriter Copy;
    while (Left > 0u && !Reader.HasFailed()) {
        const auto Taken = static_cast<u32>(std::min<usize>(Left, 64u));
        Copy.WriteBits(Reader.ReadBits(Taken), Taken);
        Left -= Taken;
    }
    return FieldBits::CopyOf(Copy);
}

bool ReplicationReceiver::Receive(const ReceivedState& State) {
    core::BitReader Reader(State.Bytes);
    if (Reader.ReadUnsigned() != SceneSerial) {
        return !Reader.HasFailed();
    }
    const u64 Tick = Reader.ReadUnsigned();
    std::vector<Entry> Entries = ReadEntries(Reader, State.PacketNumber);
    if (Reader.HasFailed()) {
        return false;
    }
    if (!FirstTick) {
        FirstTick = Tick;
        PlaybackTick = static_cast<f64>(Tick) - PlaybackDelayTicks;
    }
    LatestTick = std::max(LatestTick, Tick);
    for (Entry& Received : Entries) {
        Take(std::move(Received), State.PacketNumber, Tick);
    }
    std::erase_if(EndedByPacket, [&State](const auto& Ended) {
        return Ended.second + OldestPacketAge < State.PacketNumber;
    });
    return true;
}

std::vector<ReplicationReceiver::Entry> ReplicationReceiver::ReadEntries(
    core::BitReader& Reader,
    u32 PacketNumber
) const {
    const u32 IndexBits = core::BitsFor(Types.GetFieldCount());
    std::vector<Entry> Entries;
    while (Reader.ReadBool()) {
        Entry& Read = Entries.emplace_back();
        Read.NetId = static_cast<u32>(Reader.ReadUnsigned(std::numeric_limits<u32>::max()));
        Read.IsRemoval = Reader.ReadBool();
        if (Read.IsRemoval) {
            continue;
        }
        if (Reader.ReadBool()) {
            Read.Announcement = ReadAnnouncement(Reader);
        }
        while (Reader.ReadBool()) {
            const auto Index = static_cast<u32>(Reader.ReadBits(IndexBits));
            if (Index > Types.GetFieldCount()) {
                Reader.Fail();
            }
            Read.Fields.push_back(
                ReceivedField{.Index = Index, .Value = ReadFieldBits(Reader), .PacketNumber = PacketNumber}
            );
        }
    }
    return Entries;
}

void ReplicationReceiver::Take(Entry Received, u32 PacketNumber, u64 Tick) {
    if (Received.IsRemoval) {
        EndedByPacket.emplace(Received.NetId, PacketNumber);
        if (const auto Found = Items.find(Received.NetId); Found != Items.end()) {
            if (Found->second.Announcement) {
                Removed.push_back(Found->second.Announcement->Id);
            }
            Items.erase(Found);
        }
        return;
    }
    if (EndedByPacket.contains(Received.NetId)) {
        return;
    }
    ReceivedItem& Item = Items[Received.NetId];
    if (Received.Announcement && !Item.Announcement) {
        Item.Announcement = std::move(Received.Announcement);
    }
    for (ReceivedField& Field : Received.Fields) {
        TakeField(Item, std::move(Field), Tick);
    }
}

void ReplicationReceiver::TakeField(ReceivedItem& Item, ReceivedField Received, u64 Tick) {
    if (Received.Index == Types.GetFieldCount()) {
        if (!Item.Owner || Item.Owner->PacketNumber < Received.PacketNumber) {
            Item.Owner = std::move(Received);
        }
        return;
    }
    if (Types.GetTransform().Contain(Received.Index)) {
        Item.Track.Add(Types, Received.Index, Received.Value, Received.PacketNumber, Tick);
    }
    const auto Known = std::ranges::find(Item.Fields, Received.Index, &ReceivedField::Index);
    if (Known == Item.Fields.end()) {
        Item.Fields.push_back(std::move(Received));
    } else if (Known->PacketNumber < Received.PacketNumber) {
        Received.WasApplied = Known->WasApplied;
        *Known = std::move(Received);
    }
}

void ReplicationReceiver::AdvancePlayback() noexcept {
    if (!FirstTick) {
        return;
    }
    PlaybackTick += 1.0;
    const f64 Behind = static_cast<f64>(LatestTick) - PlaybackDelayTicks - PlaybackTick;
    PlaybackTick += std::abs(Behind) > LargestDriftTicks
        ? Behind
        : std::clamp(Behind * CorrectionRate, -LargestCorrectionPerTick, LargestCorrectionPerTick);
}

std::vector<core::Uuid> ReplicationReceiver::TakeRemoved() noexcept {
    return std::exchange(Removed, {});
}

}  // namespace plana::net
