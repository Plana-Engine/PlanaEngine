#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/FileSystem.h"

using Catch::Matchers::ContainsSubstring;

TEST_CASE("Surface material files save, load and refuse bad content", "[physics][tuning]") {
    using plana::core::ErrorCode;
    using plana::core::Json;
    const plana::test::ScopedTemporaryDirectory Folder("surface_material_files");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));

    plana::physics::SurfaceMaterialTable Table;
    REQUIRE(Table.PatchFromJson(Json{{"Ice", {{"friction", 0.07}}}}));
    REQUIRE(Table.SaveToFile(Vfs, "engine://config/surfaces.json"));
    plana::physics::SurfaceMaterialTable Loaded;
    REQUIRE(Loaded.LoadFromFile(Vfs, "engine://config/surfaces.json"));
    CHECK(Loaded.Get(plana::physics::SurfaceType::Ice).Friction == Catch::Approx(0.07f));
    const plana::core::Result<void> Unmounted = Table.SaveToFile(Vfs, "surfaces.json");
    REQUIRE_FALSE(Unmounted);
    CHECK(Unmounted.error().Code == ErrorCode::Refused);
    CHECK_THAT(Unmounted.error().Message, ContainsSubstring("surface config: 'surfaces.json' names no mount"));

    const plana::core::Result<void> Missing = Loaded.LoadFromFile(Vfs, "engine://config/missing.json");
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == ErrorCode::NotFound);

    REQUIRE(Vfs.WriteTextAtomic("engine://config/broken.json", "{ not json"));
    const plana::core::Result<void> Broken = Loaded.LoadFromFile(Vfs, "engine://config/broken.json");
    REQUIRE_FALSE(Broken);
    CHECK(Broken.error().Code == ErrorCode::InvalidData);
    CHECK_THAT(Broken.error().Message, ContainsSubstring("malformed JSON"));

    const plana::core::Result<void> UnknownSurface = Loaded.PatchFromJson(Json{{"Lava", {{"friction", 0.1}}}});
    REQUIRE_FALSE(UnknownSurface);
    CHECK_THAT(UnknownSurface.error().Message, ContainsSubstring("unknown SurfaceType 'Lava'"));
    const plana::core::Result<void> NotObject = Loaded.PatchFromJson(Json{{"Ice", 3}});
    REQUIRE_FALSE(NotObject);
    CHECK_THAT(NotObject.error().Message, ContainsSubstring("surface 'Ice' must be an object"));
    const plana::core::Result<void> BadField = Loaded.PatchFromJson(Json{{"Ice", {{"friction", "slippery"}}}});
    REQUIRE_FALSE(BadField);
    CHECK_THAT(BadField.error().Message, ContainsSubstring("surface 'Ice'"));
    const plana::core::Result<void> BadNested =
        Loaded.FromJson(Json{{"schema_version", 1}, {"surfaces", {{"Lava", {{"friction", 0.1}}}}}});
    REQUIRE_FALSE(BadNested);
    CHECK(BadNested.error().Code == ErrorCode::InvalidData);
    CHECK(Loaded.Get(plana::physics::SurfaceType::Ice).Friction == Catch::Approx(0.07f));
}
