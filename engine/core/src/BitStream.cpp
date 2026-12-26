#include "plana/core/BitStream.h"

#include <algorithm>
#include <utility>

#include "plana/core/Assert.h"
#include "plana/core/ByteIo.h"

namespace plana::core {

namespace {

constexpr u32 GroupBits = 4;

}  // namespace

void BitWriter::WriteBits(u64 Value, u32 InBitCount) {
    PLANA_ASSERT(InBitCount <= 64u && (InBitCount == 64u || (Value >> InBitCount) == 0u), "the value needs more bits");
    u32 Left = InBitCount;
    while (Left > 0u) {
        const auto Used = static_cast<u32>(BitCount % 8u);
        if (Used == 0u) {
            Bytes.push_back(0u);
        }
        const u32 Taken = std::min(8u - Used, Left);
        const u64 Mask = (u64{1} << Taken) - 1u;
        Bytes.back() = static_cast<u8>(Bytes.back() | ((Value & Mask) << Used));
        Value >>= Taken;
        BitCount += Taken;
        Left -= Taken;
    }
}

void BitWriter::WriteUnsigned(u64 Value) {
    do {
        const u64 Group = Value & ((u64{1} << GroupBits) - 1u);
        Value >>= GroupBits;
        WriteBits(Group, GroupBits);
        WriteBool(Value != 0u);
    } while (Value != 0u);
}

void BitWriter::WriteSigned(i64 Value) {
    // The sign goes to the lowest bit, so a small negative number is short too.
    const auto Raw = static_cast<u64>(Value);
    WriteUnsigned(Value < 0 ? (~Raw << 1u) | 1u : Raw << 1u);
}

void BitWriter::WriteBytes(std::span<const u8> InBytes) {
    Append(InBytes, InBytes.size() * 8u);
}

void BitWriter::WriteText(std::string_view Text) {
    WriteUnsigned(Text.size());
    WriteBytes(TextBytes(Text));
}

void BitWriter::Append(std::span<const u8> InBytes, usize InBitCount) {
    PLANA_ASSERT(InBitCount <= InBytes.size() * 8u, "the bytes hold fewer bits");
    const usize Whole = InBitCount / 8u;
    if (BitCount % 8u == 0u) {
        Bytes.insert(Bytes.end(), InBytes.begin(), InBytes.begin() + static_cast<std::ptrdiff_t>(Whole));
        BitCount += Whole * 8u;
    } else {
        for (const u8 Byte : InBytes.first(Whole)) {
            WriteBits(Byte, 8u);
        }
    }
    if (const auto Rest = static_cast<u32>(InBitCount % 8u); Rest != 0u) {
        WriteBits(InBytes[Whole] & ((1u << Rest) - 1u), Rest);
    }
}

std::vector<u8> BitWriter::TakeBytes() noexcept {
    BitCount = 0;
    return std::exchange(Bytes, {});
}

u64 BitReader::ReadBits(u32 BitCount) noexcept {
    PLANA_ASSERT(BitCount <= 64u);
    if (GetBitsLeft() < BitCount) {
        Failed = true;
        return 0u;
    }
    u64 Value = 0;
    u32 Read = 0;
    while (Read < BitCount) {
        const auto Used = static_cast<u32>(Position % 8u);
        const u32 Taken = std::min(8u - Used, BitCount - Read);
        const u64 Part = (static_cast<u64>(Bytes[Position / 8u]) >> Used) & ((u64{1} << Taken) - 1u);
        Value |= Part << Read;
        Read += Taken;
        Position += Taken;
    }
    return Value;
}

u64 BitReader::ReadUnsigned() noexcept {
    u64 Value = 0;
    for (u32 Shift = 0; Shift < 64u; Shift += GroupBits) {
        Value |= ReadBits(GroupBits) << Shift;
        if (!ReadBool()) {
            return Failed ? 0u : Value;
        }
    }
    Failed = true;
    return 0u;
}

u64 BitReader::ReadUnsigned(u64 Max) noexcept {
    const u64 Value = ReadUnsigned();
    if (Value > Max) {
        Failed = true;
        return 0u;
    }
    return Value;
}

i64 BitReader::ReadSigned() noexcept {
    const u64 Raw = ReadUnsigned();
    return static_cast<i64>((Raw & 1u) != 0u ? ~(Raw >> 1u) : Raw >> 1u);
}

std::vector<u8> BitReader::ReadBytes(usize Count) {
    if (GetBitsLeft() / 8u < Count) {
        Failed = true;
        return {};
    }
    std::vector<u8> Read(Count);
    for (u8& Byte : Read) {
        Byte = static_cast<u8>(ReadBits(8u));
    }
    return Read;
}

std::string BitReader::ReadText(usize MaxLength) {
    const std::vector<u8> Read = ReadBytes(ReadUnsigned(MaxLength));
    return std::string(AsText(Read));
}

}  // namespace plana::core
