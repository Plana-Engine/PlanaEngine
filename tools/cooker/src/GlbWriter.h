#pragma once

#include <span>
#include <string_view>
#include <vector>

#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// Builds a binary glTF file in memory: buffer views and accessors go through here, everything else is written into
// Root by the caller.
class GlbWriter {
public:
    GlbWriter();

    [[nodiscard]] u32 AddBufferView(std::span<const u8> Bytes);
    [[nodiscard]] u32 AddFloats(std::string_view Type, usize Count, std::span<const f32> Values);
    [[nodiscard]] u32 AddIndices(std::span<const u32> Indices);
    [[nodiscard]] u32 AddJoints(std::span<const u16> JointsOfFour);
    // Appends to the root array Name and returns the element's index.
    u32 Append(std::string_view Name, core::Json Element);

    [[nodiscard]] std::vector<u8> Finish() &&;

    core::Json Root;

private:
    [[nodiscard]] u32 AddAccessor(std::span<const u8> Bytes, u32 ComponentType, std::string_view Type, usize Count);

    std::vector<u8> Binary;
};

}  // namespace plana::cooker
