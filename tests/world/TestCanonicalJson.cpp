#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::string ReadWholeFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    std::ostringstream Buffer;
    Buffer << Stream.rdbuf();
    return Buffer.str();
}

}  // namespace

TEST_CASE("Canonical JSON text is stable and line-local", "[world][core][json]") {
    using plana::core::ToCanonicalJsonText;

    const plana::core::Json Value{
        {"zeta", 1},
        {"components", {{"Transform", {{"scale", {1.0f, 1.0f, 1.0f}}, {"position", {0.1f, 2.0, -3.5}}}}}},
        {"alpha", "가나다 \"quoted\""},
        {"empty_object", plana::core::Json::MakeObject()},
        {"flag", true},
        {"nothing", nullptr},
        {"tiny", 2.5e-7},
        {"big", 1.0e20},
        {"double_only", 0.1},
        {"list", plana::core::Json::MakeArray({plana::core::Json{{"b", 2}, {"a", 1}}})},
    };

    // One-line values first (sorted), then multi-line values (sorted); f32 values print without float noise.
    const std::string Expected =
        "{\n"
        "  \"alpha\": \"가나다 \\\"quoted\\\"\",\n"
        "  \"big\": 1.0e20,\n"
        "  \"double_only\": 0.1,\n"
        "  \"empty_object\": {},\n"
        "  \"flag\": true,\n"
        "  \"nothing\": null,\n"
        "  \"tiny\": 2.5e-7,\n"
        "  \"zeta\": 1,\n"
        "  \"components\": {\n"
        "    \"Transform\": {\n"
        "      \"position\": [0.1, 2.0, -3.5],\n"
        "      \"scale\": [1.0, 1.0, 1.0]\n"
        "    }\n"
        "  },\n"
        "  \"list\": [\n"
        "    {\n"
        "      \"a\": 1,\n"
        "      \"b\": 2\n"
        "    }\n"
        "  ]\n"
        "}\n";
    CHECK(ToCanonicalJsonText(Value) == Expected);

    // Parse -> write is a fixed point, and f32 values survive the text round trip exactly.
    const plana::core::Json Reparsed = plana::test::ParseJsonText(Expected);
    CHECK(ToCanonicalJsonText(Reparsed) == Expected);
    CHECK(Reparsed["components"]["Transform"]["position"][0].AsF32().value_or(0.0f) == 0.1f);
}

TEST_CASE("Committed content JSON files are in canonical form", "[world][core][json][content]") {
    // scripts/format_json.py --check enforces this in CI; this test also proves the C++ writer and the
    // Python formatter agree byte for byte on real data.
    const std::filesystem::path ContentDirectory(PLANA_TEST_CONTENT_DIR);
    std::vector<std::string> NotCanonical;
    for (const auto& DirectoryEntry : std::filesystem::recursive_directory_iterator(ContentDirectory)) {
        if (!DirectoryEntry.is_regular_file() || DirectoryEntry.path().extension() != ".json") {
            continue;
        }
        const std::string Relative =
            std::filesystem::relative(DirectoryEntry.path(), ContentDirectory).generic_string();
        // Skip the git-ignored trees (.gitignore): local-only content, the cooker's output cache (a stale
        // cook from an older writer is not a committed file), and downloaded third-party source data.
        if (Relative.starts_with("local/") || Relative.starts_with("external/") || Relative.starts_with("cooked/") ||
            Relative.starts_with("models/mpfb2_human/source/") || Relative.starts_with("models/sponza/")) {
            continue;
        }
        const std::string Text = ReadWholeFile(DirectoryEntry.path());
        const std::optional<plana::core::Json> Parsed = plana::core::Json::Parse(Text);
        if (!Parsed.has_value() || plana::core::ToCanonicalJsonText(*Parsed) != Text) {
            NotCanonical.push_back(Relative);
        }
    }
    // Test-only scenes (tests/scenes/) are committed content too.
    for (const auto& DirectoryEntry : std::filesystem::directory_iterator(PLANA_TEST_SCENE_DIR)) {
        if (!DirectoryEntry.is_regular_file() || DirectoryEntry.path().extension() != ".json") {
            continue;
        }
        const std::string Text = ReadWholeFile(DirectoryEntry.path());
        const std::optional<plana::core::Json> Parsed = plana::core::Json::Parse(Text);
        if (!Parsed.has_value() || plana::core::ToCanonicalJsonText(*Parsed) != Text) {
            NotCanonical.push_back("tests/scenes/" + DirectoryEntry.path().filename().generic_string());
        }
    }
    for (const std::string& Path : NotCanonical) {
        UNSCOPED_INFO("not canonical: " << Path);
    }
    CHECK(NotCanonical.empty());
}

TEST_CASE("Scene saves write only edited fields and keep other changes on disk", "[world][scene][json]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path TemporaryDirectory =
        plana::test::MakeUniqueTemporaryPath("plana_scene_patch_back_test");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryDirectory, Ec);
    std::filesystem::create_directories(TemporaryDirectory / "scenes", Ec);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = TemporaryDirectory.generic_string();
    REQUIRE(Vfs.Initialize(VfsConfig));

    plana::world::World LiveWorld(0x5EEDULL);
    LiveWorld.SetSceneName("patch_back");
    const auto Crate = LiveWorld.Spawn("Crate");
    LiveWorld.AddOrReplace<plana::world::TransformComponent>(Crate);
    const auto Lamp = LiveWorld.Spawn("Lamp");
    LiveWorld.AddOrReplace<plana::world::TransformComponent>(Lamp);

    const std::string Path = "engine://scenes/patch_back.scene.json";
    REQUIRE(
        Vfs.WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(plana::world::SceneSerializer::ToJson(LiveWorld)))
    );

    std::string SavedText;
    REQUIRE(Vfs.ReadText(Path, SavedText));
    CHECK(plana::core::ToCanonicalJsonText(plana::test::ParseJsonText(SavedText)) == SavedText);

    // Another designer moved the Lamp in the file (e.g. merged from git) after this session loaded it.
    plana::core::Json OnDisk = plana::test::ParseJsonText(SavedText);
    const std::string LampUuid = LiveWorld.GetUuid(Lamp).ToString();
    for (plana::core::Json& Entry : OnDisk["entities"].Elements()) {
        if (Entry["uuid"] == LampUuid) {
            Entry["components"]["Transform"]["position"] = {7.0, 0.0, 0.0};
        }
    }
    REQUIRE(Vfs.WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(OnDisk)));

    // In this session the user scaled the Crate in the Inspector (recorded right away, as DevTools does); the
    // simulation then moved it, which is not an edit.
    auto* CrateTransform = LiveWorld.TryGet<plana::world::TransformComponent>(Crate);
    REQUIRE(CrateTransform != nullptr);
    CrateTransform->Scale = plana::core::Vec3{2.0f, 2.0f, 2.0f};
    plana::world::SceneEditSet Edits;
    const std::vector<std::string> ScaleField{"scale"};
    Edits.RecordFields(LiveWorld, Crate, "Transform", ScaleField);
    CrateTransform->Position = plana::core::WorldPosition64{99.0, 0.0, 0.0};

    // Saving applies the recorded change to the file as it is on disk now (Runtime::SaveScene does the same).
    plana::core::Json ToSave = OnDisk;
    std::vector<plana::core::Uuid> Skipped;
    Edits.ApplyTo(ToSave, Skipped);
    CHECK(Skipped.empty());
    REQUIRE(Vfs.WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(ToSave)));

    std::string PatchedText;
    REQUIRE(Vfs.ReadText(Path, PatchedText));
    const plana::core::Json Patched = plana::test::ParseJsonText(PatchedText);
    const std::string CrateUuid = LiveWorld.GetUuid(Crate).ToString();
    for (const plana::core::Json& Entry : Patched["entities"].Elements()) {
        const plana::core::Json& Transform = Entry["components"]["Transform"];
        if (Entry["uuid"] == CrateUuid) {
            CHECK(Transform["scale"] == plana::core::Json({2.0, 2.0, 2.0}));
            CHECK(Transform["position"] == plana::core::Json({0.0, 0.0, 0.0}));
        } else {
            CHECK(Transform["position"] == plana::core::Json({7.0, 0.0, 0.0}));
        }
    }

    // Exactly one line differs from the file on disk before the save.
    std::istringstream BeforeLines(plana::core::ToCanonicalJsonText(OnDisk));
    std::istringstream AfterLines(PatchedText);
    std::string BeforeLine;
    std::string AfterLine;
    plana::i32 ChangedLines = 0;
    while (std::getline(BeforeLines, BeforeLine) && std::getline(AfterLines, AfterLine)) {
        ChangedLines += BeforeLine != AfterLine ? 1 : 0;
    }
    CHECK(ChangedLines == 1);

    std::filesystem::remove_all(TemporaryDirectory, Ec);
}

TEST_CASE("Compact JSON text is one line and replaces invalid UTF-8 instead of throwing", "[world][core][json]") {
    using plana::core::ToCompactJsonText;
    CHECK(ToCompactJsonText({{"id", 1}, {"ok", true}}) == R"({"id":1,"ok":true})");
    const plana::core::Json BadText = std::string("a\xff");
    CHECK(ToCompactJsonText(BadText) == "\"a\xEF\xBF\xBD\"");
}
