#pragma once

#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::ai {

// The walker a navigation mesh is built for and how finely the level is sampled. A mesh keeps away from walls by the
// walker's radius, leaves out space lower than its height and steps up ledges no higher than its climb. Across the
// floor the level is sampled every third of the radius (Recast's advice for indoor levels), so the mesh keeps exactly
// the radius from walls and a doorway a little wider than the walker stays open.
struct NavigationMeshConfig {
    f32 AgentRadiusM = 0.35f;
    f32 AgentHeightM = 1.8f;
    f32 AgentClimbM = 0.4f;
    core::Degrees MaxSlope{45.0f};
    // The size of one sample up; smaller follows steps more closely and takes longer to build.
    f32 CellHeightM = 0.1f;
};

// Where a walker can go: the floor of a level shrunk by the walker's radius, as polygons (Recast/Detour). Built from
// world-space triangles; queries take and give world positions.
class NavigationMesh final {
public:
    // Builds the mesh of the walkable surfaces among Triangles (three positions per triangle, counter-clockwise seen
    // from the side they face). Fails when there are no triangles or nothing walkable.
    [[nodiscard]] static core::Result<NavigationMesh> Build(
        std::span<const core::Vec3> Triangles,
        const NavigationMeshConfig& Config
    );

    NavigationMesh(NavigationMesh&& Other) noexcept;
    NavigationMesh& operator=(NavigationMesh&& Other) noexcept;
    NavigationMesh(const NavigationMesh&) = delete;
    NavigationMesh& operator=(const NavigationMesh&) = delete;
    ~NavigationMesh();

    // The corners of the shortest way from From to To along the mesh, starting at From and ending at To (both moved
    // onto the mesh); empty when either point is off the mesh or To cannot be reached.
    [[nodiscard]] std::vector<core::Vec3> FindPath(const core::Vec3& From, const core::Vec3& To) const;
    // The point of the mesh closest to Point, within the walker's height above or below it.
    [[nodiscard]] std::optional<core::Vec3> FindNearestPoint(const core::Vec3& Point) const;
    [[nodiscard]] u32 GetPolygonCount() const noexcept;

private:
    struct Impl;
    explicit NavigationMesh(std::unique_ptr<Impl> InSelf);

    std::unique_ptr<Impl> Self;
};

}  // namespace plana::ai
