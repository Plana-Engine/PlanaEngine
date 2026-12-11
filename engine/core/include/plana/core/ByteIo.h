#pragma once

// Reading and writing plain structs and arrays as raw bytes (cooked asset containers, audio packets, image headers).
// The size check lives in these functions, so callers check only what the file says (magic, version, a header's
// counts against chunk sizes), never sizeof against a buffer:
//   const std::optional<MeshHeader> Header = core::ReadPod<MeshHeader>(HeaderBytes);
//   if (!Header || !core::ReadPodArray(VertexBytes, OutVertices)) { return false; }
//   Writer.Add(core::BytesOfArray(Vertices));
// Values are read and written in the machine's byte order (little-endian on every platform the engine runs on);
// ReadBigEndianU32 is for formats that say otherwise (PNG).

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Types.h"

namespace plana::core {

// A type whose bytes are its value: no pointers to follow, no constructor to run.
template <typename T>
concept PodType = std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>;

// The T stored at Offset; std::nullopt when Bytes ends before sizeof(T) bytes.
template <PodType T>
[[nodiscard]] std::optional<T> ReadPod(std::span<const u8> Bytes, usize Offset = 0) noexcept {
    if (Offset > Bytes.size() || Bytes.size() - Offset < sizeof(T)) {
        return std::nullopt;
    }
    std::array<u8, sizeof(T)> Raw{};
    std::ranges::copy(Bytes.subspan(Offset, sizeof(T)), Raw.begin());
    return std::bit_cast<T>(Raw);
}

// Out becomes the Ts Bytes holds; false (Out unchanged) when Bytes is not a whole number of Ts.
template <PodType T>
[[nodiscard]] bool ReadPodArray(std::span<const u8> Bytes, std::vector<T>& Out) {
    if (Bytes.size() % sizeof(T) != 0u) {
        return false;
    }
    Out.resize(Bytes.size() / sizeof(T));
    if (!Out.empty()) {
        std::memcpy(Out.data(), Bytes.data(), Bytes.size());
    }
    return true;
}

// Out becomes the Count Ts stored at Offset; false (Out unchanged) when Bytes ends first.
template <PodType T>
[[nodiscard]] bool ReadPodArray(std::span<const u8> Bytes, usize Offset, usize Count, std::vector<T>& Out) {
    if (Offset > Bytes.size() || Count > (Bytes.size() - Offset) / sizeof(T)) {
        return false;
    }
    return ReadPodArray(Bytes.subspan(Offset, Count * sizeof(T)), Out);
}

// Big-endian u32 at Offset (PNG chunk lengths); std::nullopt when Bytes ends first.
[[nodiscard]] inline std::optional<u32> ReadBigEndianU32(std::span<const u8> Bytes, usize Offset = 0) noexcept {
    if (Offset > Bytes.size() || Bytes.size() - Offset < 4u) {
        return std::nullopt;
    }
    return (static_cast<u32>(Bytes[Offset]) << 24u) | (static_cast<u32>(Bytes[Offset + 1u]) << 16u) |
        (static_cast<u32>(Bytes[Offset + 2u]) << 8u) | static_cast<u32>(Bytes[Offset + 3u]);
}

// The bytes of Values, to write or hash.
template <PodType T>
[[nodiscard]] std::span<const u8> BytesOfArray(std::span<const T> Values) noexcept {
    const std::span<const std::byte> Bytes = std::as_bytes(Values);
    return {reinterpret_cast<const u8*>(Bytes.data()), Bytes.size()};
}

template <PodType T>
[[nodiscard]] std::span<const u8> BytesOfArray(const std::vector<T>& Values) noexcept {
    return BytesOfArray(std::span<const T>(Values));
}

// The bytes of one value.
template <PodType T>
[[nodiscard]] std::span<const u8> BytesOf(const T& Value) noexcept {
    return BytesOfArray(std::span<const T>(&Value, 1u));
}

// Copies Source into Destination at Offset. Destination is sized by the caller's own layout, so not fitting is a bug.
inline void WriteBytes(std::span<u8> Destination, usize Offset, std::span<const u8> Source) noexcept {
    PLANA_ASSERT(Offset <= Destination.size() && Destination.size() - Offset >= Source.size());
    std::ranges::copy(Source, Destination.subspan(Offset).begin());
}

// The bytes of Text, to write or hash.
[[nodiscard]] inline std::span<const u8> TextBytes(std::string_view Text) noexcept {
    return {reinterpret_cast<const u8*>(Text.data()), Text.size()};
}

// Bytes read as text (JSON chunks, names in a cooked name table).
[[nodiscard]] inline std::string_view AsText(std::span<const u8> Bytes) noexcept {
    return {reinterpret_cast<const char*>(Bytes.data()), Bytes.size()};
}

}  // namespace plana::core
