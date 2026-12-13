#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "plana/ai/NavigationMesh.h"
#include "plana/core/Math.h"

namespace {

using plana::core::Vec3;

// Adds the quad a-b-c-d as two triangles facing Outward.
void AddQuad(std::vector<Vec3>& Triangles, Vec3 A, Vec3 B, Vec3 C, Vec3 D, Vec3 Outward) {
    if (glm::dot(glm::cross(B - A, C - A), Outward) < 0.0f) {
        std::swap(B, D);
    }
    Triangles.insert(Triangles.end(), {A, B, C, A, C, D});
}

// Adds a solid box from Low to High, every face facing out.
void AddBox(std::vector<Vec3>& Triangles, Vec3 Low, Vec3 High) {
    const auto Corner = [&](plana::i32 X, plana::i32 Y, plana::i32 Z) {
        return Vec3{X != 0 ? High.x : Low.x, Y != 0 ? High.y : Low.y, Z != 0 ? High.z : Low.z};
    };
    AddQuad(Triangles, Corner(0, 1, 0), Corner(1, 1, 0), Corner(1, 1, 1), Corner(0, 1, 1), {0.0f, 1.0f, 0.0f});
    AddQuad(Triangles, Corner(0, 0, 0), Corner(1, 0, 0), Corner(1, 0, 1), Corner(0, 0, 1), {0.0f, -1.0f, 0.0f});
    AddQuad(Triangles, Corner(1, 0, 0), Corner(1, 1, 0), Corner(1, 1, 1), Corner(1, 0, 1), {1.0f, 0.0f, 0.0f});
    AddQuad(Triangles, Corner(0, 0, 0), Corner(0, 1, 0), Corner(0, 1, 1), Corner(0, 0, 1), {-1.0f, 0.0f, 0.0f});
    AddQuad(Triangles, Corner(0, 0, 1), Corner(1, 0, 1), Corner(1, 1, 1), Corner(0, 1, 1), {0.0f, 0.0f, 1.0f});
    AddQuad(Triangles, Corner(0, 0, 0), Corner(1, 0, 0), Corner(1, 1, 0), Corner(0, 1, 0), {0.0f, 0.0f, -1.0f});
}

// A 10 x 10 m floor with a 2 m high wall along x = 0 from z = -5 to WallEndZ.
std::vector<Vec3> FloorWithWall(plana::f32 WallEndZ) {
    std::vector<Vec3> Triangles;
    AddBox(Triangles, {-5.0f, -0.2f, -5.0f}, {5.0f, 0.0f, 5.0f});
    AddBox(Triangles, {-0.25f, 0.0f, -5.0f}, {0.25f, 2.0f, WallEndZ});
    return Triangles;
}

plana::f32 PathLength(const std::vector<Vec3>& Path) {
    plana::f32 Length = 0.0f;
    for (plana::usize Index = 1; Index < Path.size(); ++Index) {
        Length += glm::length(Path[Index] - Path[Index - 1]);
    }
    return Length;
}

}  // namespace

TEST_CASE("A path goes around a wall through the gap at its end", "[ai][navmesh]") {
    const std::vector<Vec3> Level = FloorWithWall(3.0f);
    plana::core::Result<plana::ai::NavigationMesh> Mesh = plana::ai::NavigationMesh::Build(Level, {});
    REQUIRE(Mesh.has_value());
    CHECK(Mesh->GetPolygonCount() > 0u);

    const Vec3 From{-3.0f, 0.0f, -3.0f};
    const Vec3 To{3.0f, 0.0f, -3.0f};
    const std::vector<Vec3> Path = Mesh->FindPath(From, To);
    REQUIRE(Path.size() >= 3u);
    CHECK(glm::length(Path.front() - From) < 0.2f);
    CHECK(glm::length(Path.back() - To) < 0.2f);
    // Through the 2 m gap past the wall's end (z = 3), keeping the walker's radius off the wall.
    CHECK(std::ranges::any_of(Path, [](const Vec3& Corner) {
        return Corner.z > 3.3f;
    }));
    CHECK(PathLength(Path) > 13.0f);
    // The same level builds the same mesh and the same path.
    plana::core::Result<plana::ai::NavigationMesh> Again = plana::ai::NavigationMesh::Build(Level, {});
    REQUIRE(Again.has_value());
    CHECK(Again->FindPath(From, To) == Path);
}

TEST_CASE("No path crosses a wall with no gap", "[ai][navmesh]") {
    plana::core::Result<plana::ai::NavigationMesh> Mesh = plana::ai::NavigationMesh::Build(FloorWithWall(5.0f), {});
    REQUIRE(Mesh.has_value());
    CHECK(Mesh->FindPath({-3.0f, 0.0f, -3.0f}, {3.0f, 0.0f, -3.0f}).empty());
    // The same side is still reachable.
    CHECK_FALSE(Mesh->FindPath({-3.0f, 0.0f, -3.0f}, {-3.0f, 0.0f, 3.0f}).empty());
}

TEST_CASE("The nearest point of the mesh lies on the floor, kept off the walls", "[ai][navmesh]") {
    plana::core::Result<plana::ai::NavigationMesh> Mesh = plana::ai::NavigationMesh::Build(FloorWithWall(3.0f), {});
    REQUIRE(Mesh.has_value());
    // Points with no mesh near come back far away, which fails every check below.
    const Vec3 Missing{99.0f, 99.0f, 99.0f};
    const Vec3 OnFloor = Mesh->FindNearestPoint({-2.0f, 0.5f, 0.0f}).value_or(Missing);
    CHECK(OnFloor.y == Catch::Approx(0.0f).margin(0.15f));
    CHECK(OnFloor.x == Catch::Approx(-2.0f).margin(0.05f));
    // Inside the wall: the closest walkable point is at least the walker's radius from it.
    const Vec3 NearWall = Mesh->FindNearestPoint({0.0f, 0.0f, -2.0f}).value_or(Missing);
    CHECK(std::abs(NearWall.x) >= 0.25f + 0.35f - 0.15f);
    CHECK(std::abs(NearWall.x) < 2.0f);
    // Far from the floor there is none.
    CHECK_FALSE(Mesh->FindNearestPoint({20.0f, 0.0f, 20.0f}).has_value());
}

TEST_CASE("A navigation mesh needs whole triangles with a walkable floor", "[ai][navmesh]") {
    const std::vector<Vec3> NotTriangles{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
    plana::core::Result<plana::ai::NavigationMesh> Broken = plana::ai::NavigationMesh::Build(NotTriangles, {});
    REQUIRE_FALSE(Broken.has_value());
    CHECK(Broken.error().Code == plana::core::ErrorCode::InvalidData);

    // A wall alone has nothing to walk on.
    std::vector<Vec3> WallOnly;
    AddQuad(
        WallOnly,
        {0.0f, 0.0f, 0.0f},
        {4.0f, 0.0f, 0.0f},
        {4.0f, 3.0f, 0.0f},
        {0.0f, 3.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}
    );
    plana::core::Result<plana::ai::NavigationMesh> Upright = plana::ai::NavigationMesh::Build(WallOnly, {});
    REQUIRE_FALSE(Upright.has_value());
    CHECK(Upright.error().Code == plana::core::ErrorCode::InvalidData);
}
