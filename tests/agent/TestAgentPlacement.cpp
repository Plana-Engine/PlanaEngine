#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTerrain.h"
#include "TestValueOf.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

using Problems = std::vector<std::string>;

struct Shape {
    std::string_view Name;
    core::DVec3 Position{0.0, 0.0, 0.0};
    core::DVec3 SizeM{1.0, 1.0, 1.0};
    std::string_view Mesh = asset::BuiltinBoxMeshPath;
    std::string_view Parent{};
    core::DVec3 RotationDeg{0.0, 0.0, 0.0};
};

[[nodiscard]] core::Json ToJson(const core::DVec3& Value) {
    return core::Json::MakeArray({Value.x, Value.y, Value.z});
}

struct Room {
    test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::EditSource Source = agent::EditSource::Agent("test");

    Room() {
        REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-agent-placement")));
        Engine.ClearWorldScene("placement");
    }

    core::Json Run(std::string_view Command, const core::Json& Params) {
        const core::Result<core::Json> Done = Commands.Invoke(Command, Params, Source);
        return test::ValueOf(Done);
    }
    static Problems Read(const core::Json& Response) {
        Problems Told;
        if (const core::Json* const Listed = Response.Find("placement_problems")) {
            for (const core::Json& Problem : Listed->Elements()) {
                const std::string* const Text = Problem.AsString();
                REQUIRE(Text != nullptr);
                Told.push_back(*Text);
            }
        }
        return Told;
    }

    core::Json SpawnEntity(const Shape& Asked, const core::Json& MoreComponents = core::Json::MakeObject()) {
        core::Json Components = MoreComponents;
        Components["Transform"] = core::Json{
            {"position", ToJson(Asked.Position)},
            {"rotation", ToJson(Asked.RotationDeg)},
            {"scale", ToJson(Asked.SizeM)},
        };
        if (!Asked.Parent.empty()) {
            Components["ChildOf"] = core::Json{{"parent", Asked.Parent}};
        }
        return Run("entity_spawn", {{"name", Asked.Name}, {"primitive", Asked.Mesh}, {"components", Components}});
    }
    Problems Spawn(const Shape& Asked, const core::Json& MoreComponents = core::Json::MakeObject()) {
        return Read(SpawnEntity(Asked, MoreComponents));
    }
    void SpawnFloor() {
        CHECK(Spawn({.Name = "Floor", .Position = {0.0, -0.1, 0.0}, .SizeM = {10.0, 0.2, 10.0}}).empty());
    }
    // 1.6 m wide, 0.75 m high: a board on four legs.
    void SpawnDesk() {
        CHECK(
            Run("entity_spawn", {{"name", "Desk"}, {"components", {{"Transform", core::Json::MakeObject()}}}})
                .Find("placement_problems") == nullptr
        );
        for (const f64 X : {-0.75, 0.75}) {
            for (const f64 Z : {-0.35, 0.35}) {
                SpawnEntity({.Name = "Leg", .Position = {X, 0.35, Z}, .SizeM = {0.05, 0.7, 0.05}, .Parent = "Desk"});
            }
        }
        CHECK(
            Spawn({.Name = "Board", .Position = {0.0, 0.725, 0.0}, .SizeM = {1.6, 0.05, 0.8}, .Parent = "Desk"}).empty()
        );
    }
};

}  // namespace

TEST_CASE("A thing that stands on the floor or against a wall has no placement problem", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    CHECK(Yard.Spawn({.Name = "Crate", .Position = {0.0, 0.5, 0.0}}).empty());
    CHECK(Yard.Spawn({.Name = "Wall", .Position = {2.0, 1.5, 0.0}, .SizeM = {0.2, 3.0, 4.0}}).empty());
    CHECK(Yard.Spawn({.Name = "Shelf", .Position = {1.75, 1.2, 0.0}, .SizeM = {0.3, 0.04, 1.0}}).empty());
    CHECK(Yard.Spawn({.Name = "Ball", .Position = {-2.0, 0.5, 0.0}, .Mesh = asset::BuiltinSphereMeshPath}).empty());
}

TEST_CASE("A spawned or moved thing that touches nothing is told how high it floats", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    const core::Json Chair = Yard.SpawnEntity({.Name = "Chair", .Position = {0.0, 0.62, 0.0}});
    CHECK(Room::Read(Chair) == Problems{"floats 0.12 m above 'Floor'"});

    const auto Patch = [&](const core::Json& Changes) {
        core::Json Params = Changes;
        Params["uuid"] = Chair["uuid"];
        return Room::Read(Yard.Run("entity_patch", Params));
    };
    const auto MoveTo = [&](const core::DVec3& Position) {
        return Patch({{"components", {{"Transform", {{"position", ToJson(Position)}}}}}});
    };
    CHECK(Patch({{"set_name", "Stool"}}).empty());
    CHECK(MoveTo({0.0, 0.5, 0.0}).empty());
    CHECK(MoveTo({0.0, 1.5, 0.0}) == Problems{"floats 1.00 m above 'Floor'"});
    CHECK(MoveTo({20.0, 0.5, 0.0}) == Problems{"floats, with nothing below it"});
}

TEST_CASE("A thin leg between the measured rays still holds a wide thing up", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    CHECK(Yard.Spawn({.Name = "Beam", .Position = {0.0, 1.0, 0.0}, .SizeM = {9.0, 0.1, 9.0}}).size() == 1u);
    CHECK(
        Yard.Spawn({.Name = "Post", .Position = {0.03, 0.475, 0.03}, .SizeM = {0.02, 0.95, 0.02}, .Parent = "Beam"})
            .size() == 1u
    );
}

TEST_CASE("An overlap is told with the shortest way out", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    REQUIRE(Yard.Spawn({.Name = "Wall", .Position = {2.0, 1.5, 0.0}, .SizeM = {0.2, 3.0, 4.0}}).empty());
    CHECK(
        Yard.Spawn({.Name = "Crate", .Position = {1.48, 0.5, 0.0}}) ==
        Problems{"overlaps 'Wall'; moving it by [-0.08, 0.00, 0.00] takes it out"}
    );
    CHECK(
        Yard.Spawn({.Name = "Buried", .Position = {-2.0, 0.35, 0.0}}) ==
        Problems{"overlaps 'Floor'; moving it by [0.00, 0.15, 0.00] takes it out"}
    );
    CHECK(
        Yard.Spawn({.Name = "Mirrored", .Position = {-2.0, 0.35, 3.0}, .SizeM = {-1.0, 1.0, 1.0}}) ==
        Problems{"overlaps 'Floor'; moving it by [0.00, 0.15, 0.00] takes it out"}
    );
}

TEST_CASE("A thing sunk into a floor without thickness is told the way up", "[agent][placement]") {
    Room Yard;
    CHECK(Yard.Spawn({.Name = "Ground", .SizeM = {10.0, 1.0, 10.0}, .Mesh = asset::BuiltinPlaneMeshPath}).empty());
    CHECK(Yard.Spawn({.Name = "Crate", .Position = {0.0, 0.5, 0.0}}).empty());
    CHECK(
        Yard.Spawn({.Name = "Buried", .Position = {3.0, 0.2, 0.0}, .RotationDeg = {0.0, 30.0, 0.0}}) ==
        Problems{"overlaps 'Ground'; moving it by [0.00, 0.30, 0.00] takes it out"}
    );
}

TEST_CASE("Only the drawn shape counts, not the empty room under a desk", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    Yard.SpawnDesk();
    CHECK(Yard.Spawn({.Name = "Bin", .Position = {0.0, 0.2, 0.0}, .SizeM = {0.3, 0.4, 0.3}}).empty());
    CHECK(
        Yard.Spawn({.Name = "Tall bin", .Position = {0.5, 0.37, 0.0}, .SizeM = {0.3, 0.74, 0.3}}) ==
        Problems{"overlaps 'Desk'; moving it by [0.00, -0.04, 0.00] takes it out"}
    );
    CHECK(
        Yard.Spawn({.Name = "Mug", .Position = {0.0, 0.95, 0.0}, .SizeM = {0.1, 0.1, 0.1}}) ==
        Problems{"floats 0.15 m above 'Desk'"}
    );
}

TEST_CASE("A thing that falls by itself does not float", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    const Shape InTheAir{.Name = "Barrel", .Position = {0.0, 1.0, 0.0}};
    CHECK(Yard.Spawn(InTheAir, {{"RigidBody", {{"motion_kind", "Dynamic"}}}}).empty());
    CHECK(
        Yard.Spawn({.Name = "Lift", .Position = {3.0, 1.0, 0.0}}, {{"RigidBody", {{"motion_kind", "Kinematic"}}}})
            .size() == 1u
    );
}

TEST_CASE("A person's edits are not checked, because the person sees them", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    Yard.Source = agent::EditSource::Person();
    CHECK(Yard.Spawn({.Name = "Chair", .Position = {0.0, 0.62, 0.0}}).empty());
}

TEST_CASE("Walls that meet in a corner are no overlap, two things in one place are", "[agent][placement]") {
    Room Yard;
    Yard.SpawnFloor();
    REQUIRE(Yard.Spawn({.Name = "Wall", .Position = {2.0, 1.5, 0.0}, .SizeM = {0.2, 3.0, 4.0}}).empty());
    CHECK(Yard.Spawn({.Name = "Side", .Position = {0.1, 1.5, 1.9}, .SizeM = {4.0, 3.0, 0.2}}).empty());
    REQUIRE(Yard.Spawn({.Name = "Crate", .Position = {-2.0, 0.5, -2.0}}).empty());
    CHECK(Yard.Spawn({.Name = "Copy", .Position = {-2.0, 0.5, -2.0}}).size() == 1u);
}

TEST_CASE("A thing on a terrain may stand on a slope, but not float or be buried", "[agent][placement][terrain]") {
    Room Yard;
    asset::TerrainAssetData Slope{};
    Slope.Header = {.SampleCountX = 65u, .SampleCountZ = 65u, .CellSizeM = 1.0f, .LowestM = 0.0f, .HighestM = 32.0f};
    for (u32 Z = 0; Z < 65u; ++Z) {
        for (u32 X = 0; X < 65u; ++X) {
            Slope.Heights.push_back(static_cast<u16>(X * 65535u / 64u));
            Slope.LayerWeightsRgba8.push_back(255u);
        }
    }
    const asset::TerrainLease Lease =
        Yard.Engine.GetAssetManager().RegisterMemoryTerrain("game://test/slope.terrain.json", std::move(Slope));
    // Its middle is 16 m high and it rises 0.5 m per meter along +X.
    CHECK(
        Yard.Run(
                "entity_spawn",
                {{"name", "Hill"},
                 {"components",
                  {{"Transform", {{"position", {0.0, -16.0, 0.0}}}},
                   {"Terrain", core::Json::MakeObject()},
                   {"Collider", {{"shape", "Terrain"}, {"terrain_asset_path", "game://test/slope.terrain.json"}}}}}}
        ).Find("placement_problems") == nullptr
    );

    CHECK(Yard.Spawn({.Name = "Crate", .Position = {0.0, 0.5, 0.0}}).empty());
    CHECK(Yard.Spawn({.Name = "High", .Position = {0.0, 1.05, 5.0}}) == Problems{"floats 0.30 m above 'Hill'"});
    CHECK(
        Yard.Spawn({.Name = "Buried", .Position = {0.0, -0.05, 10.0}}) ==
        Problems{"overlaps 'Hill'; moving it by [0.00, 0.30, 0.00] takes it out"}
    );
    CHECK(Yard.Spawn({.Name = "Beside", .Position = {50.0, 40.0, 0.0}}) == Problems{"floats, with nothing below it"});
}
