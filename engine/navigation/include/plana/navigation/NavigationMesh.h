#pragma once

#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::core {
class JobSystem;
}

namespace plana::navigation {

// World-axis box, centered in the mesh's own space. Navigation expands it by the walker's radius and headroom.
struct NavigationObstacle {
    core::Vec3 Center{};
    core::Vec3 HalfExtents{};
    bool operator==(const NavigationObstacle&) const = default;
};

struct NavigationMeshConfig {
    f32 AgentRadiusM = 0.35f;
    f32 AgentHeightM = 1.8f;
    f32 AgentClimbM = 0.4f;
    core::Degrees MaxSlope{45.0f};
    f32 CellHeightM = 0.1f;
    i32 TileSizeCells = 64;
    bool operator==(const NavigationMeshConfig&) const = default;
};

// Where a walker can go: the floor of a level shrunk by the walker's radius, as polygons (Recast/Detour). Built from
// float triangles in the mesh's own space (NavigationService keeps them as offsets from its origin); queries take and
// give positions in that space.
class NavigationMesh final {
public:
    [[nodiscard]] static core::Result<NavigationMesh> Build(
        std::span<const core::Vec3> Triangles,
        const NavigationMeshConfig& Config,
        core::JobSystem* Jobs = nullptr,
        const NavigationMesh* Previous = nullptr,
        std::span<const u8> Cooked = {}
    );

    [[nodiscard]] bool ReusesStaticTilesOf(const NavigationMesh& Previous) const;
    [[nodiscard]] bool HasObstacles(std::span<const NavigationObstacle> Boxes) const;
    [[nodiscard]] core::Result<NavigationMesh> WithObstacles(std::vector<NavigationObstacle> Boxes) const;

    // Static tiles only. A mismatched tile is baked from the current collider input on Build.
    [[nodiscard]] std::vector<u8> Cook() const;

    NavigationMesh(NavigationMesh&& Other) noexcept;
    NavigationMesh& operator=(NavigationMesh&& Other) noexcept;
    NavigationMesh(const NavigationMesh&) = delete;
    NavigationMesh& operator=(const NavigationMesh&) = delete;
    ~NavigationMesh();

    // The shortest path's start, the corners where it turns and its end; empty when no path joins them.
    [[nodiscard]] std::vector<core::Vec3> FindPath(const core::Vec3& From, const core::Vec3& To) const;
    [[nodiscard]] std::optional<core::Vec3> FindNearestPoint(const core::Vec3& Point) const;
    [[nodiscard]] u32 GetPolygonCount() const noexcept;

    [[nodiscard]] u32 GetTileCount() const noexcept;
    [[nodiscard]] u32 GetRebuiltTileCount() const noexcept;

private:
    struct Impl;
    explicit NavigationMesh(std::unique_ptr<Impl> InSelf);

    std::unique_ptr<Impl> Self;
};

}  // namespace plana::navigation
