#include "plana/core/ContentHash.h"

namespace plana::core {

namespace {

constexpr u64 MixAvalanche64(u64 Value) noexcept {
    Value ^= Value >> 30u;
    Value *= 0xBF58476D1CE4E5B9ULL;
    Value ^= Value >> 27u;
    Value *= 0x94D049BB133111EBULL;
    Value ^= Value >> 31u;
    return Value;
}

}  // namespace

Uuid ComputeContentHash128(std::span<const u8> Bytes) noexcept {
    constexpr u64 BasisA = 14695981039346656037ULL;
    constexpr u64 BasisB = 0x6C62272E07BB0142ULL;
    constexpr u64 PrimeA = 1099511628211ULL;
    constexpr u64 PrimeB = 0x00000100000001B3ULL;

    u64 LaneA = BasisA ^ static_cast<u64>(Bytes.size());
    u64 LaneB = BasisB ^ (static_cast<u64>(Bytes.size()) * 0x9E3779B97F4A7C15ULL);

    for (usize Index = 0; Index < Bytes.size(); ++Index) {
        const auto ByteValue = static_cast<u64>(Bytes[Index]);
        LaneA = (LaneA ^ ByteValue) * PrimeA;
        LaneB = (LaneB ^ (ByteValue + (Index & 0xFFu))) * PrimeB;
    }

    u64 High = MixAvalanche64(LaneA ^ (LaneB << 1u));
    u64 Low = MixAvalanche64(LaneB ^ (LaneA >> 1u));
    if (High == 0 && Low == 0) {
        Low = 1;
    }
    return Uuid{High, Low};
}

}  // namespace plana::core
