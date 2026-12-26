#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>

#include "plana/core/Types.h"

namespace plana::core {

[[nodiscard]] inline f32 SrgbToLinear(f32 Encoded) noexcept {
    return Encoded <= 0.04045f ? Encoded / 12.92f : std::pow((Encoded + 0.055f) / 1.055f, 2.4f);
}

[[nodiscard]] inline f32 LinearToSrgb(f32 Linear) noexcept {
    return Linear <= 0.0031308f ? Linear * 12.92f : 1.055f * std::pow(Linear, 1.0f / 2.4f) - 0.055f;
}

[[nodiscard]] inline f32 SrgbByteToLinear(u8 Encoded) noexcept {
    static const std::array<f32, 256> LinearValues = [] {
        std::array<f32, 256> Values{};
        for (usize Byte = 0; Byte < Values.size(); ++Byte) {
            Values[Byte] = SrgbToLinear(static_cast<f32>(Byte) / 255.0f);
        }
        return Values;
    }();
    return LinearValues[Encoded];
}

// Encodes without a power per call: the byte is how many of the 255 values where the rounded curve steps up it reaches.
[[nodiscard]] inline u8 LinearToSrgbByte(f32 Linear) noexcept {
    constexpr usize CellCount = 4096;
    struct StepTable {
        // SmallestLinear[Byte] is the smallest value that encodes to Byte.
        std::array<f32, 257> SmallestLinear{};
        std::array<u8, CellCount + 1> ByteAtCell{};

        StepTable() {
            const auto Encode = [](f32 Value) {
                return static_cast<usize>(std::lround(LinearToSrgb(Value) * 255.0f));
            };
            for (usize Byte = 1; Byte < 256; ++Byte) {
                u32 Below = 0;
                u32 Reached = std::bit_cast<u32>(1.0f);
                while (Reached - Below > 1u) {
                    const u32 Middle = Below + (Reached - Below) / 2u;
                    (Encode(std::bit_cast<f32>(Middle)) >= Byte ? Reached : Below) = Middle;
                }
                SmallestLinear[Byte] = std::bit_cast<f32>(Reached);
            }
            SmallestLinear[256] = std::numeric_limits<f32>::infinity();
            for (usize Cell = 0; Cell <= CellCount; ++Cell) {
                ByteAtCell[Cell] = static_cast<u8>(Encode(static_cast<f32>(Cell) / static_cast<f32>(CellCount)));
            }
        }
    };
    static const StepTable Table;
    const f32 Clamped = Linear > 0.0f ? std::min(Linear, 1.0f) : 0.0f;
    usize Byte = Table.ByteAtCell[static_cast<usize>(Clamped * static_cast<f32>(CellCount))];
    while (Clamped >= Table.SmallestLinear[Byte + 1]) {
        ++Byte;
    }
    return static_cast<u8>(Byte);
}

}  // namespace plana::core
