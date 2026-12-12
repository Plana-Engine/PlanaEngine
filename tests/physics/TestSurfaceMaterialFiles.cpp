#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

using Catch::Matchers::ContainsSubstring;

TEST_CASE("Surface material files save, load and refuse bad content", "[physics][tuning]") {
    using plana::core::ErrorCode;
    using plana::core::Json;
    using plana::physics::SurfaceMaterialsTuningParams;
    using plana::physics::SurfaceType;
    const plana::test::ScopedTemporaryDirectory Folder("surface_material_files");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));

    plana::world::World Saved;
    plana::physics::PhysicsWorld::RegisterComponents(Saved);
    plana::world::TuningDomainRegistry SavedDomains;
    plana::world::RegisterWorldTuningDomains(SavedDomains, Saved);
    const plana::world::TuningDomainEntry* SavedDomain = SavedDomains.Find("surface_materials");
    REQUIRE(SavedDomain != nullptr);
    REQUIRE(Saved.PatchTuning("surface_materials", Json{{"ice_friction", 0.07}}));
    REQUIRE(SavedDomain->SaveToFileFunction(Vfs, "engine://config/surfaces.json"));

    plana::world::World Loaded;
    plana::physics::PhysicsWorld::RegisterComponents(Loaded);
    plana::world::TuningDomainRegistry LoadedDomains;
    plana::world::RegisterWorldTuningDomains(LoadedDomains, Loaded);
    const plana::world::TuningDomainEntry* LoadedDomain = LoadedDomains.Find("surface_materials");
    REQUIRE(LoadedDomain != nullptr);
    REQUIRE(LoadedDomain->LoadFromFileFunction(Vfs, "engine://config/surfaces.json"));
    const auto& Surfaces = Loaded.GetTuning<SurfaceMaterialsTuningParams>();
    CHECK(Surfaces.Get(SurfaceType::Ice).Friction == Catch::Approx(0.07f));
    CHECK(
        Surfaces.Get(SurfaceType::Asphalt).Friction == Catch::Approx(SurfaceMaterialsTuningParams{}.Asphalt.Friction)
    );

    const plana::core::Result<void> UnknownSurface =
        Loaded.PatchTuning("surface_materials", Json{{"lava_friction", 0.1}});
    REQUIRE_FALSE(UnknownSurface);
    CHECK_THAT(UnknownSurface.error().Message, ContainsSubstring("lava_friction"));
    const plana::core::Result<void> BadField =
        Loaded.PatchTuning("surface_materials", Json{{"ice_friction", "slippery"}});
    REQUIRE_FALSE(BadField);
    CHECK(BadField.error().Code == ErrorCode::InvalidData);
    CHECK_THAT(BadField.error().Message, ContainsSubstring("ice_friction"));
    CHECK_FALSE(Loaded.PatchTuning("surface_materials", Json{{"ice_restitution", 2.0}}));
    CHECK(Surfaces.Get(SurfaceType::Ice).Friction == Catch::Approx(0.07f));
}

TEST_CASE("Every surface type reads its own surface material fields", "[physics][tuning]") {
    using plana::physics::SurfaceMaterialsTuningParams;
    using plana::physics::SurfaceType;
    plana::world::World Tunings;
    Tunings.RegisterTuning<SurfaceMaterialsTuningParams>();
    plana::core::Json Patch = plana::core::Json::MakeObject();
    for (plana::u8 Index = 0; Index < static_cast<plana::u8>(SurfaceType::Count); ++Index) {
        const std::string Prefix =
            plana::core::JsonKeyFromCppName(plana::core::EnumName(static_cast<SurfaceType>(Index)));
        Patch[Prefix + "_friction"] = 0.01 * (Index + 1);
        Patch[Prefix + "_restitution"] = 0.02 * (Index + 1);
        Patch[Prefix + "_traction_scale"] = 0.03 * (Index + 1);
    }
    REQUIRE(Tunings.PatchTuning("surface_materials", Patch));
    const auto& Surfaces = Tunings.GetTuning<SurfaceMaterialsTuningParams>();
    for (plana::u8 Index = 0; Index < static_cast<plana::u8>(SurfaceType::Count); ++Index) {
        const auto Type = static_cast<SurfaceType>(Index);
        INFO(plana::core::EnumName(Type));
        CHECK(Surfaces.Get(Type).Friction == Catch::Approx(0.01 * (Index + 1)));
        CHECK(Surfaces.Get(Type).Restitution == Catch::Approx(0.02 * (Index + 1)));
        CHECK(Surfaces.Get(Type).TractionScale == Catch::Approx(0.03 * (Index + 1)));
    }
}
