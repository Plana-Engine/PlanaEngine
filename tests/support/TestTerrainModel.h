#pragma once

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <span>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::test {

inline void WriteBytes(const std::filesystem::path& Path, std::string_view Bytes) {
    std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
    Output.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
    REQUIRE(Output.good());
}

// <Name>.gltf and its buffer, from three corners per triangle. A cooked model faces the other way than its glTF.
inline void WriteTerrainModel(
    const std::filesystem::path& Directory,
    std::string_view Name,
    std::span<const core::Vec3> Corners
) {
    core::Vec3 Low{std::numeric_limits<f32>::max()};
    core::Vec3 High{std::numeric_limits<f32>::lowest()};
    for (const core::Vec3& Corner : Corners) {
        Low = glm::min(Low, Corner);
        High = glm::max(High, Corner);
    }
    WriteBytes(
        Directory / std::format("{}.bin", Name),
        {reinterpret_cast<const char*>(Corners.data()), Corners.size_bytes()}
    );
    WriteBytes(
        Directory / std::format("{}.gltf", Name),
        std::format(
            R"({{"asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}], "nodes": [{{"mesh": 0}}],
            "meshes": [{{"primitives": [{{"attributes": {{"POSITION": 0}}}}]}}],
            "accessors": [{{"bufferView": 0, "componentType": 5126, "count": {}, "type": "VEC3",
                            "min": [{}, {}, {}], "max": [{}, {}, {}]}}],
            "bufferViews": [{{"buffer": 0, "byteLength": {}}}],
            "buffers": [{{"uri": "{}.bin", "byteLength": {}}}]}})",
            Corners.size(),
            Low.x,
            Low.y,
            Low.z,
            High.x,
            High.y,
            High.z,
            Corners.size_bytes(),
            Name,
            Corners.size_bytes()
        )
    );
}

}  // namespace plana::test
