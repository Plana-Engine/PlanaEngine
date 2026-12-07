#include "plana/core/Uuid.h"

#include <array>
#include <random>

namespace plana::core {

namespace {

[[nodiscard]] constexpr u64 SplitMix64(u64& State) noexcept {
    State += 0x9E3779B97F4A7C15ULL;
    u64 Z = State;
    Z = (Z ^ (Z >> 30u)) * 0xBF58476D1CE4E5B9ULL;
    Z = (Z ^ (Z >> 27u)) * 0x94D049BB133111EBULL;
    return Z ^ (Z >> 31u);
}

[[nodiscard]] constexpr i32 HexValue(char Ch) noexcept {
    if (Ch >= '0' && Ch <= '9') {
        return Ch - '0';
    }
    if (Ch >= 'a' && Ch <= 'f') {
        return 10 + (Ch - 'a');
    }
    if (Ch >= 'A' && Ch <= 'F') {
        return 10 + (Ch - 'A');
    }
    return -1;
}

}  // namespace

Uuid Uuid::FromSeed(u64 Seed, u64 Counter) noexcept {
    // Four Feistel rounds over the (Seed, Counter) halves: a bijection on 128 bits, so two different pairs (two
    // worlds, two clients, two streaming cells) never give the same Uuid except through the 6 stamped version bits.
    constexpr std::array<u64, 4> RoundKeys{
        0x9E3779B97F4A7C15ULL,
        0xD6E8FEB86659FD93ULL,
        0xA0761D6478BD642FULL,
        0xE7037ED1A0B428DBULL,
    };
    u64 Left = Seed;
    u64 Right = Counter;
    for (const u64 RoundKey : RoundKeys) {
        u64 State = Right ^ RoundKey;
        const u64 Next = Left ^ SplitMix64(State);
        Left = Right;
        Right = Next;
    }
    u64 WordHigh = Left;
    u64 WordLow = Right;

    // Stamp RFC-4122 version 4 & variant 1 bits for standard UUID tool compatibility.
    WordHigh = (WordHigh & 0xFFFFFFFFFFFF0FFFULL) | 0x0000000000004000ULL;
    WordLow = (WordLow & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL;
    return Uuid{WordHigh, WordLow};
}

Uuid Uuid::NewRandom() {
    std::random_device Device;
    const auto NextWord = [&Device]() {
        return (static_cast<u64>(Device()) << 32u) | static_cast<u64>(Device());
    };
    u64 WordHigh = NextWord();
    u64 WordLow = NextWord();
    WordHigh = (WordHigh & 0xFFFFFFFFFFFF0FFFULL) | 0x0000000000004000ULL;
    WordLow = (WordLow & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL;
    return Uuid{WordHigh, WordLow};
}

Uuid Uuid::FromName(std::string_view LogicalName) noexcept {
    const u64 BaseHash = HashString64(LogicalName);
    u64 Secondary = 0xCBF29CE484222325ULL ^ static_cast<u64>(LogicalName.size());
    for (const char Ch : LogicalName) {
        Secondary ^= static_cast<u64>(static_cast<u8>(Ch)) + 0x9E3779B97F4A7C15ULL;
        Secondary = SplitMix64(Secondary);
    }
    u64 WordHigh = BaseHash;
    u64 WordLow = Secondary;
    WordHigh = (WordHigh & 0xFFFFFFFFFFFF0FFFULL) | 0x0000000000005000ULL;
    WordLow = (WordLow & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL;
    return Uuid{WordHigh, WordLow};
}

bool Uuid::TryParse(std::string_view Text, Uuid& OutUuid) noexcept {
    // Canonical 36-char format: 8-4-4-4-12, or compact 32-char hex format.
    if (Text.size() != 36 && Text.size() != 32) {
        return false;
    }

    u64 WordHigh = 0;
    u64 WordLow = 0;
    usize NibbleIndex = 0;

    for (usize CharacterIndex = 0; CharacterIndex < Text.size(); ++CharacterIndex) {
        const char Ch = Text[CharacterIndex];
        if (Text.size() == 36 &&
            (CharacterIndex == 8 || CharacterIndex == 13 || CharacterIndex == 18 || CharacterIndex == 23)) {
            if (Ch != '-') {
                return false;
            }
            continue;
        }
        const i32 Value = HexValue(Ch);
        if (Value < 0) {
            return false;
        }
        if (NibbleIndex < 16) {
            WordHigh = (WordHigh << 4u) | static_cast<u64>(Value);
        } else {
            WordLow = (WordLow << 4u) | static_cast<u64>(Value);
        }
        ++NibbleIndex;
    }

    if (NibbleIndex != 32) {
        return false;
    }
    OutUuid = Uuid{WordHigh, WordLow};
    return true;
}

std::string Uuid::ToString() const {
    static constexpr std::array<char, 16> HexDigits =
        {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

    std::string Out(36, '0');
    Out[8] = '-';
    Out[13] = '-';
    Out[18] = '-';
    Out[23] = '-';

    usize WritePosition = 0;
    for (usize Nibble = 0; Nibble < 32; ++Nibble) {
        if (WritePosition == 8 || WritePosition == 13 || WritePosition == 18 || WritePosition == 23) {
            ++WritePosition;
        }
        const u64 Word = (Nibble < 16) ? High : Low;
        const usize LocalNibble = (Nibble < 16) ? Nibble : (Nibble - 16);
        const u32 Shift = static_cast<u32>((15u - LocalNibble) * 4u);
        Out[WritePosition++] = HexDigits[static_cast<usize>((Word >> Shift) & 0xFULL)];
    }
    return Out;
}

}  // namespace plana::core
