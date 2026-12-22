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

    [[nodiscard]] std::vector<u8> Cook() const;

    NavigationMesh(NavigationMesh&& Other) noexcept;
    NavigationMesh& operator=(NavigationMesh&& Other) noexcept;
    NavigationMesh(const NavigationMesh&) = delete;
    NavigationMesh& operator=(const NavigationMesh&) = delete;
    ~NavigationMesh();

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
