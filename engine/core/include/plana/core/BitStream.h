#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::core {

// Bits a value of 0 to MaxValue needs.
[[nodiscard]] constexpr u32 BitsFor(u64 MaxValue) noexcept {
    u32 Bits = 0;
    while (MaxValue != 0u) {
        ++Bits;
        MaxValue >>= 1u;
    }
    return Bits;
}

class BitWriter {
public:
    void WriteBits(u64 Value, u32 BitCount);
    void WriteBool(bool Value) {
        WriteBits(Value ? 1u : 0u, 1u);
    }
    // Small numbers take few bits: 4 bits of value and one that says whether more follow.
    void WriteUnsigned(u64 Value);
    void WriteSigned(i64 Value);
    void WriteBytes(std::span<const u8> Bytes);
    void WriteText(std::string_view Text);
    // The first BitCount bits of another writer's bytes.
    void Append(std::span<const u8> Bytes, usize BitCount);

    [[nodiscard]] usize GetBitCount() const noexcept {
        return BitCount;
    }
    [[nodiscard]] usize GetByteCount() const noexcept {
        return Bytes.size();
    }
    [[nodiscard]] std::span<const u8> GetBytes() const noexcept {
        return Bytes;
    }
    [[nodiscard]] std::vector<u8> TakeBytes() noexcept;
    // Starts anew in the same memory.
    void Clear() noexcept {
        Bytes.clear();
        BitCount = 0;
    }

private:
    std::vector<u8> Bytes;
    usize BitCount = 0;
};

// Reads what a BitWriter wrote, from bytes that may be cut short or made up. A read past the end gives zeros and turns
// HasFailed() on for good, so a caller reads everything first and asks once before it uses any of it.
class BitReader {
public:
    explicit BitReader(std::span<const u8> InBytes) noexcept
        : Bytes(InBytes) {}

    [[nodiscard]] u64 ReadBits(u32 BitCount) noexcept;
    [[nodiscard]] bool ReadBool() noexcept {
        return ReadBits(1u) != 0u;
    }
    [[nodiscard]] u64 ReadUnsigned() noexcept;
    // Fails for a number above Max.
    [[nodiscard]] u64 ReadUnsigned(u64 Max) noexcept;
    [[nodiscard]] i64 ReadSigned() noexcept;
    [[nodiscard]] std::vector<u8> ReadBytes(usize Count);
    [[nodiscard]] std::string ReadText(usize MaxLength);

    void Fail() noexcept {
        Failed = true;
    }
    [[nodiscard]] bool HasFailed() const noexcept {
        return Failed;
    }
    [[nodiscard]] usize GetBitsLeft() const noexcept {
        return Failed ? 0u : (Bytes.size() * 8u) - Position;
    }

private:
    std::span<const u8> Bytes;
    usize Position = 0;
    bool Failed = false;
};

}  // namespace plana::core
