#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestPaths.h"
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
        {"Zeta", 1},
        {"Components", {{"Transform", {{"Scale", {1.0f, 1.0f, 1.0f}}, {"Position", {0.1f, 2.0, -3.5}}}}}},
        {"Alpha", "가나다 \"quoted\""},
        {"EmptyObject", plana::core::Json::MakeObject()},
        {"Flag", true},
        {"Nothing", nullptr},
        {"Tiny", 2.5e-7},
        {"Big", 1.0e20},
        {"DoubleOnly", 0.1},
        {"List", plana::core::Json::MakeArray({plana::core::Json{{"b", 2}, {"a", 1}}})},
    };

    const std::string Expected =
        "{\n"
        "  \"Alpha\": \"가나다 \\\"quoted\\\"\",\n"
        "  \"Big\": 1.0e20,\n"
        "  \"DoubleOnly\": 0.1,\n"
        "  \"EmptyObject\": {},\n"
        "  \"Flag\": true,\n"
        "  \"Nothing\": null,\n"
        "  \"Tiny\": 2.5e-7,\n"
        "  \"Zeta\": 1,\n"
        "  \"Components\": {\n"
        "    \"Transform\": {\n"
        "      \"Position\": [0.1, 2.0, -3.5],\n"
        "      \"Scale\": [1.0, 1.0, 1.0]\n"
        "    }\n"
        "  },\n"
        "  \"List\": [\n"
        "    {\n"
        "      \"a\": 1,\n"
        "      \"b\": 2\n"
        "    }\n"
        "  ]\n"
        "}\n";
    CHECK(ToCanonicalJsonText(Value) == Expected);

    const plana::core::Json Reparsed = plana::test::ParseJsonText(Expected);
    CHECK(ToCanonicalJsonText(Reparsed) == Expected);
    CHECK(Reparsed["Components"]["Transform"]["Position"][0].AsF32() == 0.1f);
}

TEST_CASE("Committed content JSON files are in canonical form", "[world][core][json][content]") {
    std::vector<std::string> NotCanonical;
    for (const std::filesystem::path& Root :
         {plana::test::GetContentDirectory(), plana::test::GetTestGameContentDirectory()}) {
        for (const auto& DirectoryEntry : std::filesystem::recursive_directory_iterator(Root)) {
            if (!DirectoryEntry.is_regular_file() || DirectoryEntry.path().extension() != ".json") {
                continue;
            }
            const std::string Relative = std::filesystem::relative(DirectoryEntry.path(), Root).generic_string();
            if (Relative.starts_with("local/") || Relative.starts_with("external/") ||
                Relative.starts_with("cooked/") || Relative.starts_with("models/mpfb2_human/source/")) {
                continue;
            }
            const std::string Text = ReadWholeFile(DirectoryEntry.path());
            const plana::core::Result<plana::core::Json> Parsed = plana::core::Json::Parse(Text);
            if (!Parsed.has_value() || plana::core::ToCanonicalJsonText(*Parsed) != Text) {
                NotCanonical.push_back((Root / Relative).generic_string());
            }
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
    Vfs.Initialize(VfsConfig);

    plana::world::World LiveWorld(0x5EEDULL);
    LiveWorld.SetSceneName("patch_back");
    const auto Crate = LiveWorld.Spawn("Crate");
    LiveWorld.AddOrReplace<plana::world::TransformComponent>(
        Crate,
        plana::world::TransformComponent{.Scale = plana::core::Vec3{1.5f, 1.5f, 1.5f}}
    );
    const auto Lamp = LiveWorld.Spawn("Lamp");
    LiveWorld.AddOrReplace<plana::world::TransformComponent>(Lamp);

    const std::string Path = "engine://scenes/patch_back.scene.json";
    REQUIRE(
        Vfs.WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(plana::world::SceneSerializer::ToJson(LiveWorld)))
    );

    const plana::core::Result<std::string> SavedTextRead = Vfs.ReadText(Path);
    REQUIRE(SavedTextRead);
    const std::string& SavedText = *SavedTextRead;
    CHECK(plana::core::ToCanonicalJsonText(plana::test::ParseJsonText(SavedText)) == SavedText);

    plana::core::Json OnDisk = plana::test::ParseJsonText(SavedText);
    const std::string LampUuid = LiveWorld.GetUuid(Lamp).ToString();
    for (plana::core::Json& Entry : OnDisk["Entities"].Elements()) {
        if (Entry["Uuid"] == LampUuid) {
            Entry["Components"]["Transform"]["Position"] = {7.0, 0.0, 0.0};
        }
    }
    REQUIRE(Vfs.WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(OnDisk)));

    auto* CrateTransform = LiveWorld.TryGet<plana::world::TransformComponent>(Crate);
    REQUIRE(CrateTransform != nullptr);
    auto EditedCrateTransform = *CrateTransform;
    EditedCrateTransform.Scale = plana::core::Vec3{2.0f, 2.0f, 2.0f};
    LiveWorld.Set(Crate, EditedCrateTransform);
    plana::world::SceneEditSet Edits;
    const std::vector<std::string> ScaleField{"Scale"};
    Edits.RecordFields(LiveWorld, Crate, "Transform", ScaleField);
    EditedCrateTransform.Position = plana::core::WorldPosition64{99.0, 0.0, 0.0};
    LiveWorld.Set(Crate, EditedCrateTransform);

    plana::core::Json ToSave = OnDisk;
    const std::vector<plana::core::Uuid> Skipped = Edits.ApplyTo(ToSave);
    CHECK(Skipped.empty());
    REQUIRE(Vfs.WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(ToSave)));

    const plana::core::Result<std::string> PatchedTextRead = Vfs.ReadText(Path);
    REQUIRE(PatchedTextRead);
    const std::string& PatchedText = *PatchedTextRead;
    const plana::core::Json Patched = plana::test::ParseJsonText(PatchedText);
    const std::string CrateUuid = LiveWorld.GetUuid(Crate).ToString();
    for (const plana::core::Json& Entry : Patched["Entities"].Elements()) {
        const plana::core::Json& Transform = Entry["Components"]["Transform"];
        if (Entry["Uuid"] == CrateUuid) {
            CHECK(Transform["Scale"] == plana::core::Json({2.0, 2.0, 2.0}));
            CHECK_FALSE(Transform.Contains("Position"));
        } else {
            CHECK(Transform["Position"] == plana::core::Json({7.0, 0.0, 0.0}));
        }
    }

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
