#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/navigation/Navigation.h"
#include "plana/navigation/NavigationMesh.h"

namespace {

using plana::core::Vec3;

void AddQuad(std::vector<Vec3>& Triangles, Vec3 A, Vec3 B, Vec3 C, Vec3 D, Vec3 Outward) {
    if (glm::dot(glm::cross(B - A, C - A), Outward) < 0.0f) {
        std::swap(B, D);
    }
    Triangles.insert(Triangles.end(), {A, B, C, A, C, D});
}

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

TEST_CASE("Navigation tiles keep seams connected and reuse only unchanged inputs", "[navigation][navmesh]") {
    using plana::navigation::NavigationMesh;
    std::vector<Vec3> Level;
    AddBox(Level, {-18.0f, -0.2f, 1.0f}, {18.0f, 0.0f, 5.0f});
    const Vec3 From{-16.0f, 0.0f, 3.0f};
    const Vec3 To{16.0f, 0.0f, 3.0f};
    const auto Initial = NavigationMesh::Build(Level, {});
    REQUIRE(Initial.has_value());
    CHECK(Initial->GetTileCount() == 6u);
    CHECK(Initial->GetRebuiltTileCount() == 6u);
    CHECK(PathLength(Initial->FindPath(From, To)) == Catch::Approx(32.0f).margin(0.1f));
    const auto Cooked = Initial->Cook();
    const auto Loaded = NavigationMesh::Build(Level, {}, nullptr, nullptr, Cooked);
    REQUIRE(Loaded);
    CHECK(Loaded->GetRebuiltTileCount() == 0u);
    CHECK(Loaded->FindPath(From, To) == Initial->FindPath(From, To));
    CHECK(Loaded->Cook() == Cooked);
    auto Damaged = Cooked;
    Damaged.back() ^= 1u;
    const auto Recovered = NavigationMesh::Build(Level, {}, nullptr, nullptr, Damaged);
    REQUIRE(Recovered);
    CHECK(Recovered->GetRebuiltTileCount() == 6u);
    const auto Resized = NavigationMesh::Build(Level, {.TileSizeCells = 32}, nullptr, nullptr, Cooked);
    REQUIRE(Resized);
    CHECK(Resized->GetRebuiltTileCount() > 6u);
    const auto Same = NavigationMesh::Build(Level, {}, nullptr, &*Initial);
    REQUIRE(Same.has_value());
    CHECK(Same->GetRebuiltTileCount() == 0u);
    CHECK(Same->FindPath(From, To) == Initial->FindPath(From, To));

    // The wall touches the erosion margins of both neighbours across x=0.
    AddBox(Level, {-0.1f, 0.0f, 1.0f}, {0.1f, 2.0f, 5.0f});
    const auto Reloaded = NavigationMesh::Build(Level, {}, nullptr, nullptr, Cooked);
    REQUIRE(Reloaded);
    CHECK(Reloaded->GetRebuiltTileCount() == 2u);
    CHECK(Reloaded->FindPath(From, To).empty());
    const auto Changed = NavigationMesh::Build(Level, {}, nullptr, &*Initial);
    REQUIRE(Changed.has_value());
    CHECK(Changed->GetRebuiltTileCount() == 2u);
    CHECK(Changed->FindPath(From, To).empty());
    CHECK_FALSE(Initial->FindPath(From, To).empty());
    const auto Smaller = NavigationMesh::Build(Level, {.TileSizeCells = 32}, nullptr, &*Changed);
    REQUIRE(Smaller.has_value());
    CHECK(Smaller->GetTileCount() > Changed->GetTileCount());
    CHECK(Smaller->FindPath(From, To).empty());
    CHECK_FALSE(NavigationMesh::Build(Level, {.TileSizeCells = 0}).has_value());
}

TEST_CASE("A straight path keeps no corner where it crosses the corner of four tiles", "[navigation][navmesh]") {
    std::vector<Vec3> Level;
    AddBox(Level, {-5.0f, -0.2f, -5.0f}, {5.0f, 0.0f, 5.0f});
    const auto Mesh = plana::navigation::NavigationMesh::Build(Level, {});
    REQUIRE(Mesh.has_value());
    REQUIRE(Mesh->GetTileCount() == 4u);
    const auto TopView = [](Vec3 Point) {
        return plana::core::Vec2{Point.x, Point.z};
    };
    const auto CheckStraight = [&Mesh, &TopView](Vec3 From, Vec3 To) {
        const std::vector<Vec3> Path = Mesh->FindPath(From, To);
        REQUIRE(Path.size() == 2u);
        CHECK(glm::length(TopView(Path.front()) - TopView(From)) < 0.01f);
        CHECK(glm::length(TopView(Path.back()) - TopView(To)) < 0.01f);
    };
    CheckStraight({-3.0f, 0.0f, -0.01f}, {3.0f, 0.0f, 0.01f});
    CheckStraight({-3.0f, 0.0f, -3.0f}, {3.0f, 0.0f, 3.0f});
    CheckStraight({-3.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f});
}

TEST_CASE("A single tile and distant islands share the same grid", "[navigation][navmesh]") {
    std::vector<Vec3> Level;
    AddBox(Level, {1.0f, -0.2f, 1.0f}, {5.0f, 0.0f, 5.0f});
    const auto SingleIsland = Level;
    const auto One = plana::navigation::NavigationMesh::Build(Level, {});
    REQUIRE(One.has_value());
    CHECK(One->GetTileCount() == 1u);
    AddBox(Level, {1002.0f, -0.2f, 1.0f}, {1005.0f, 0.0f, 5.0f});
    const auto Islands = plana::navigation::NavigationMesh::Build(Level, {}, nullptr, &*One);
    REQUIRE(Islands.has_value());
    CHECK(Islands->GetTileCount() == 2u);
    CHECK(Islands->GetRebuiltTileCount() == 1u);
    const auto Removed = plana::navigation::NavigationMesh::Build(SingleIsland, {}, nullptr, &*Islands);
    REQUIRE(Removed.has_value());
    CHECK(Removed->GetRebuiltTileCount() == 0u);
    CHECK(Removed->GetTileCount() == 1u);
    CHECK_FALSE(Removed->FindNearestPoint({1003.0f, 0.0f, 3.0f}).has_value());
    CHECK(Islands->FindNearestPoint({1003.0f, 0.0f, 3.0f}).has_value());
    CHECK(Islands->FindPath({3.0f, 0.0f, 3.0f}, {1003.0f, 0.0f, 3.0f}).empty());
}

TEST_CASE("A path goes around a wall through the gap at its end", "[navigation][navmesh]") {
    const std::vector<Vec3> Level = FloorWithWall(3.0f);
    plana::core::Result<plana::navigation::NavigationMesh> Mesh = plana::navigation::NavigationMesh::Build(Level, {});
    REQUIRE(Mesh.has_value());
    CHECK(Mesh->GetPolygonCount() > 0u);

    const Vec3 From{-3.0f, 0.0f, -3.0f};
    const Vec3 To{3.0f, 0.0f, -3.0f};
    const std::vector<Vec3> Path = Mesh->FindPath(From, To);
    REQUIRE(Path.size() >= 3u);
    CHECK(glm::length(Path.front() - From) < 0.2f);
    CHECK(glm::length(Path.back() - To) < 0.2f);
    CHECK(std::ranges::any_of(Path, [](const Vec3& Corner) {
        return Corner.z > 3.3f;
    }));
    CHECK(PathLength(Path) > 13.0f);
    plana::core::Result<plana::navigation::NavigationMesh> Again = plana::navigation::NavigationMesh::Build(Level, {});
    REQUIRE(Again.has_value());
    CHECK(Again->FindPath(From, To) == Path);
}

TEST_CASE("No path crosses a wall with no gap", "[navigation][navmesh]") {
    plana::core::Result<plana::navigation::NavigationMesh> Mesh =
        plana::navigation::NavigationMesh::Build(FloorWithWall(5.0f), {});
    REQUIRE(Mesh.has_value());
    CHECK(Mesh->FindPath({-3.0f, 0.0f, -3.0f}, {3.0f, 0.0f, -3.0f}).empty());
    CHECK_FALSE(Mesh->FindPath({-3.0f, 0.0f, -3.0f}, {-3.0f, 0.0f, 3.0f}).empty());
}

TEST_CASE("The nearest point of the mesh lies on the floor, kept off the walls", "[navigation][navmesh]") {
    plana::core::Result<plana::navigation::NavigationMesh> Mesh =
        plana::navigation::NavigationMesh::Build(FloorWithWall(3.0f), {});
    REQUIRE(Mesh.has_value());
    const Vec3 Missing{99.0f, 99.0f, 99.0f};
    const Vec3 OnFloor = Mesh->FindNearestPoint({-2.0f, 0.5f, 0.0f}).value_or(Missing);
    CHECK(OnFloor.y == Catch::Approx(0.0f).margin(0.15f));
    CHECK(OnFloor.x == Catch::Approx(-2.0f).margin(0.05f));
    const Vec3 NearWall = Mesh->FindNearestPoint({0.0f, 0.0f, -2.0f}).value_or(Missing);
    CHECK(std::abs(NearWall.x) >= 0.25f + 0.35f - 0.15f);
    CHECK(std::abs(NearWall.x) < 2.0f);
    CHECK_FALSE(Mesh->FindNearestPoint({20.0f, 0.0f, 20.0f}).has_value());
}

TEST_CASE("A navigation mesh needs whole triangles with a walkable floor", "[navigation][navmesh]") {
    const std::vector<Vec3> NotTriangles{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
    plana::core::Result<plana::navigation::NavigationMesh> Broken =
        plana::navigation::NavigationMesh::Build(NotTriangles, {});
    REQUIRE_FALSE(Broken.has_value());
    CHECK(Broken.error().Code == plana::core::ErrorCode::InvalidData);

    std::vector<Vec3> WallOnly;
    AddQuad(
        WallOnly,
        {0.0f, 0.0f, 0.0f},
        {4.0f, 0.0f, 0.0f},
        {4.0f, 3.0f, 0.0f},
        {0.0f, 3.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}
    );
    plana::core::Result<plana::navigation::NavigationMesh> Upright =
        plana::navigation::NavigationMesh::Build(WallOnly, {});
    REQUIRE_FALSE(Upright.has_value());
    CHECK(Upright.error().Code == plana::core::ErrorCode::InvalidData);
}

TEST_CASE("A long floor makes a few polygons, and the mesh follows a ridge's height", "[navigation][navmesh]") {
    std::vector<Vec3> Corridor;
    AddBox(Corridor, {-20.0f, -0.2f, -2.0f}, {20.0f, 0.0f, 2.0f});
    plana::core::Result<plana::navigation::NavigationMesh> Long =
        plana::navigation::NavigationMesh::Build(Corridor, {});
    REQUIRE(Long.has_value());
    CHECK(Long->GetPolygonCount() >= 3u);
    CHECK(Long->GetPolygonCount() < 50u);

    std::vector<Vec3> Ridge;
    AddQuad(
        Ridge,
        {-5.0f, 0.0f, -2.0f},
        {0.0f, 0.5f, -2.0f},
        {0.0f, 0.5f, 2.0f},
        {-5.0f, 0.0f, 2.0f},
        {0.0f, 1.0f, 0.0f}
    );
    AddQuad(
        Ridge,
        {0.0f, 0.5f, -2.0f},
        {5.0f, 0.0f, -2.0f},
        {5.0f, 0.0f, 2.0f},
        {0.0f, 0.5f, 2.0f},
        {0.0f, 1.0f, 0.0f}
    );
    plana::core::Result<plana::navigation::NavigationMesh> Hill = plana::navigation::NavigationMesh::Build(Ridge, {});
    REQUIRE(Hill.has_value());
    const Vec3 Top = Hill->FindNearestPoint({0.0f, 1.0f, 0.0f}).value_or(Vec3{99.0f, 99.0f, 99.0f});
    CHECK(Top.y == Catch::Approx(0.5f).margin(0.15f));
}

TEST_CASE("Navigation obstacles cover more than eight tiles and restore the original mesh", "[navigation][navmesh]") {
    using namespace plana::navigation;
    std::vector<Vec3> Level;
    AddBox(Level, {-10.0f, -0.2f, -10.0f}, {10.0f, 0.0f, 10.0f});
    const auto Base = NavigationMesh::Build(Level, {});
    REQUIRE(Base);
    REQUIRE(Base->GetTileCount() > 8u);
    const Vec3 From{-8.0f, 0.0f, 2.0f};
    const Vec3 To{8.0f, 0.0f, 2.0f};
    const auto Straight = Base->FindPath(From, To);
    REQUIRE_FALSE(Straight.empty());
    const auto Blocked = Base->WithObstacles({{.Center = {0.0f, 1.0f, 0.0f}, .HalfExtents = {11.0f, 1.0f, 11.0f}}});
    REQUIRE(Blocked);
    CHECK(Blocked->GetRebuiltTileCount() == Base->GetTileCount());
    CHECK(Blocked->GetTileCount() == 0u);
    CHECK(Blocked->FindPath(From, To).empty());
    const auto Cooked = Blocked->Cook();
    CHECK(Cooked.size() > Base->Cook().size());
    const auto Loaded = NavigationMesh::Build(Level, {}, nullptr, nullptr, Cooked);
    REQUIRE(Loaded);
    CHECK(Loaded->GetRebuiltTileCount() == 0u);
    CHECK(Loaded->FindPath(From, To) == Straight);
    CHECK(Loaded->Cook() == Cooked);
    const auto Covered = Loaded->WithObstacles({{.Center = {0.0f, 1.0f, 0.0f}, .HalfExtents = {11.0f, 1.0f, 11.0f}}});
    REQUIRE(Covered);
    CHECK(Covered->GetTileCount() == 0u);
    const auto Wall = Blocked->WithObstacles({{.Center = {0.0f, 1.0f, 0.0f}, .HalfExtents = {0.1f, 1.0f, 11.0f}}});
    REQUIRE(Wall);
    CHECK(Wall->FindPath(From, To).empty());
    const auto Moved = Wall->WithObstacles({{.Center = {0.0f, 1.0f, 2.0f}, .HalfExtents = {0.1f, 1.0f, 1.0f}}});
    REQUIRE(Moved);
    CHECK(PathLength(Moved->FindPath(From, To)) > PathLength(Straight));
    CHECK(Moved->GetRebuiltTileCount() < Base->GetTileCount());
    const auto Restored = Moved->WithObstacles({});
    REQUIRE(Restored);
    CHECK(Restored->FindPath(From, To) == Straight);
    CHECK(Base->FindPath(From, To) == Straight);
}

TEST_CASE("Navigation obstacles leave the floor above them connected", "[navigation][navmesh]") {
    std::vector<Vec3> Level;
    AddBox(Level, {1.0f, -0.2f, 1.0f}, {6.0f, 0.0f, 6.0f});
    AddBox(Level, {1.0f, 3.8f, 1.0f}, {6.0f, 4.0f, 6.0f});
    const auto Base = plana::navigation::NavigationMesh::Build(Level, {});
    REQUIRE(Base);
    const auto Wall = Base->WithObstacles({{.Center = {3.5f, 1.0f, 3.5f}, .HalfExtents = {0.2f, 1.0f, 4.0f}}});
    REQUIRE(Wall);
    CHECK(Wall->FindPath({2.0f, 0.0f, 3.0f}, {5.0f, 0.0f, 3.0f}).empty());
    CHECK_FALSE(Wall->FindPath({2.0f, 4.0f, 3.0f}, {5.0f, 4.0f, 3.0f}).empty());
}

TEST_CASE("A covered tile cannot hide the removal of another island", "[navigation][navmesh]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(1);
    plana::navigation::NavigationState Service;
    std::vector<Vec3> One;
    AddBox(One, {1.0f, -0.2f, 1.0f}, {6.0f, 0.0f, 6.0f});
    auto Both = One;
    AddBox(Both, {16.0f, -0.2f, 1.0f}, {21.0f, 0.0f, 6.0f});
    Service.Build({}, Both);
    REQUIRE(Service.TryGetMesh());
    REQUIRE(Service.TryGetMesh()->GetTileCount() == 2u);
    Service.UpdateObstacles({{.Center = {3.5f, 1.0f, 3.5f}, .HalfExtents = {3.0f, 1.0f, 3.0f}}});
    REQUIRE(Service.TryGetMesh()->GetTileCount() == 1u);
    const plana::u64 Version = Service.GetMeshVersion();
    Service.BeginRebuild({}, Both, Jobs);
    Service.FinishRebuild(Jobs);
    CHECK(Service.GetMeshVersion() == Version);
    const Vec3 Removed{18.0f, 0.0f, 3.5f};
    REQUIRE(Service.TryGetMesh()->FindNearestPoint(Removed));
    Service.BeginRebuild({}, One, Jobs);
    Service.FinishRebuild(Jobs);
    REQUIRE(Service.TryGetMesh());
    CHECK(Service.GetMeshVersion() > Version);
    CHECK_FALSE(Service.TryGetMesh()->FindNearestPoint(Removed));
}

TEST_CASE(
    "Rebuilding identical local tiles at a new origin publishes a new mesh only on finish",
    "[navigation][navmesh]"
) {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(1);
    plana::navigation::NavigationState Service;
    std::vector<Vec3> Level;
    AddBox(Level, {1.0f, -0.2f, 1.0f}, {6.0f, 0.0f, 6.0f});
    Service.Build({}, Level);
    REQUIRE(Service.TryGetMesh());
    const plana::u64 OriginalVersion = Service.GetMeshVersion();
    const plana::core::WorldPosition64 NewOrigin{500.0, 0.0, 200.0};
    Service.BeginRebuild(NewOrigin, Level, Jobs);
    CHECK(Service.GetOrigin() == plana::core::WorldPosition64{});
    CHECK(Service.GetMeshVersion() == OriginalVersion);
    Service.FinishRebuild(Jobs);
    REQUIRE(Service.TryGetMesh());
    CHECK(Service.GetOrigin() == NewOrigin);
    CHECK(Service.GetMeshVersion() > OriginalVersion);
}

TEST_CASE("A copy made during a navigation rebuild finishes it the same way", "[navigation][navmesh][snapshot]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(1);
    plana::navigation::NavigationState Played;
    std::vector<Vec3> Level;
    AddBox(Level, {1.0f, -0.2f, 1.0f}, {6.0f, 0.0f, 6.0f});
    Played.Build({}, Level);
    AddBox(Level, {16.0f, -0.2f, 1.0f}, {21.0f, 0.0f, 6.0f});
    Played.BeginRebuild({}, Level, Jobs);
    plana::navigation::NavigationState Saved = Played;
    Played.FinishRebuild(Jobs);
    Saved.FinishRebuild(Jobs);
    REQUIRE(Played.TryGetMesh());
    CHECK(Played.TryGetMesh()->GetTileCount() == 2u);
    CHECK(Saved.TryGetMesh() == Played.TryGetMesh());
    CHECK(Saved.GetMeshVersion() == Played.GetMeshVersion());
}
