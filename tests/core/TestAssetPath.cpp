#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "TestJsonText.h"
#include "TestResult.h"
#include "plana/core/AssetPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace {

using namespace plana;
using Catch::Matchers::ContainsSubstring;

}  // namespace

TEST_CASE("A content path names its content root", "[core][asset_path]") {
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::Mesh, "engine://models/box/mesh_0"));
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::Sound, "game://music/theme.ogg"));
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::SoundCue, "game://audio/door.soundcue.json"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::SoundCue, "game://audio/door.wav"));
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::Behavior, "game://behaviors/chaser.behavior.json"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::Behavior, "game://behaviors/chaser.json"));
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::UiScreen, "game://ui/pause_menu.ui.json"));
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::UiScreen, "engine://ui/pause_menu.ui.json"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::UiScreen, "game://ui/pause_menu.json"));
    CHECK_THAT(
        plana::test::FailureMessage(
            core::CheckAssetPathForm(core::AssetPathKind::UiScreen, "engine://ui/editor/shell.ui.json")
        ),
        ContainsSubstring("Editor UI")
    );
    CHECK_THAT(
        plana::test::FailureMessage(
            core::CheckAssetPathForm(core::AssetPathKind::UiScreen, "game://ui/editor/tool.ui.json")
        ),
        ContainsSubstring("Editor UI")
    );
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::Sequence, "game://sequences/intro.sequence.json"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::Sequence, "game://sequences/intro.json"));
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::AnimationGraph, "game://graphs/walk.animgraph.json"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::AnimationGraph, "game://graphs/walk.json"));
    CHECK_THAT(
        plana::test::FailureMessage(core::CheckAssetPathForm(core::AssetPathKind::Texture, "textures/odd.png")),
        ContainsSubstring("is not a texture path")
    );
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::Texture, "engine://"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::Texture, "game://"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::Texture, "engine://textures\\odd.png"));
    CHECK(core::CheckAssetPathForm(core::AssetPathKind::Prefab, "game://prefabs/a/b.prefab.json"));
    CHECK_FALSE(core::CheckAssetPathForm(core::AssetPathKind::Prefab, "game://prefabs/a\\b.prefab.json"));
}

TEST_CASE("Every content path kind has its own words", "[core][asset_path]") {
    std::set<std::string_view> Names;
    for (const core::AssetPathKind Kind : core::EnumValues<core::AssetPathKind>) {
        const std::string_view Name = core::DescribeAssetPathKind(Kind);
        CHECK_FALSE(Name.empty());
        CHECK(Names.insert(Name).second);
    }
    CHECK(Names.size() == core::EnumValues<core::AssetPathKind>.size());
}

TEST_CASE("A content path field reads only a path of its kind", "[core][asset_path]") {
    using Codec = core::FieldCodec<core::AnimationClipPath>;
    const core::Result<core::AnimationClipPath> Read = Codec::FromJson(core::Json("engine://motions/walk"));
    REQUIRE(Read);
    CHECK(Read->GetPath() == "engine://motions/walk");
    CHECK(Codec::ToJson(*Read) == core::Json("engine://motions/walk"));

    const core::Result<core::AnimationClipPath> None = Codec::FromJson(core::Json(""));
    REQUIRE(None);
    CHECK_FALSE(None->IsSet());

    CHECK(test::FailureMessage(Codec::FromJson(core::Json(3))) == "expected an animation clip path string");
    CHECK_THAT(
        test::FailureMessage(Codec::FromJson(core::Json("motions/walk"))),
        ContainsSubstring("is not an animation clip path")
    );
}

TEST_CASE("A content file reads its paths only in the form of their kind", "[core][asset_path]") {
    const core::Json File =
        test::ParseJsonText(R"({"texture": "engine://particles/textures/smoke", "clips": ["engine://a", "game://b"]})");
    core::JsonObjectReader Reader(File, "effect.particle.json");
    core::TexturePath Texture;
    std::vector<core::AnimationClipPath> Clips;
    Reader.Read("texture", Texture);
    Reader.Read("clips", Clips);
    REQUIRE(Reader.Finish());
    CHECK(Texture.GetPath() == "engine://particles/textures/smoke");
    CHECK(Clips == std::vector{core::AnimationClipPath("engine://a"), core::AnimationClipPath("game://b")});

    for (const std::string_view Text : {R"({"texture": ""})", R"({"texture": "particles/textures/smoke"})"}) {
        const core::Json Bad = test::ParseJsonText(Text);
        core::JsonObjectReader BadReader(Bad, "effect.particle.json");
        BadReader.Read("texture", Texture);
        CHECK_THAT(test::FailureMessage(BadReader.Finish()), ContainsSubstring("effect.particle.json.texture"));
    }
    const core::Json BadList = test::ParseJsonText(R"({"clips": ["engine://a", "b"]})");
    core::JsonObjectReader ListReader(BadList, "graph.animgraph.json");
    ListReader.Read("clips", Clips);
    CHECK_THAT(test::FailureMessage(ListReader.Finish()), ContainsSubstring("is not an animation clip path"));
}

TEST_CASE("A path put together at run time names the game's own content", "[core][asset_path]") {
    const std::string Card = "ace";
    CHECK(core::TexturePath::InGame("ui/cards/" + Card) == core::TexturePath("game://ui/cards/ace"));
}
