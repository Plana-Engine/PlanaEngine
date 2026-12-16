// The runtime side of VideoNode: a shown Node plays its video with its sound, the picture follows the sound's cursor,
// a Node not shown in a frame stops its video, and a video that ends asks once for its FinishedAction.

#include <catch2/catch_test_macros.hpp>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "UiVideoPlayers.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/StringId.h"

#if defined(PLANA_HAS_COOKER)
#include "TestTwoColorsIvf.h"
#include "plana/cooker/VideoCooker.h"

using namespace plana;

namespace {

constexpr u32 HalfSecondFrames = core::AudioSampleRateHz / 2u;

struct FakeTextures {
    std::map<u32, usize> SizeBytes;
    std::map<u32, u32> Uploads;
    u32 Next = 10u;

    runtime::UiVideoTextures Make() {
        return runtime::UiVideoTextures{
            .Create =
                [this](u32 Width, u32 Height) {
                    SizeBytes[Next] = static_cast<usize>(Width) * Height;
                    return Next++;
                },
            .Upload =
                [this](u32 Texture, std::span<const u8> Pixels) {
                    ++Uploads[Texture];
                    return SizeBytes.at(Texture) == Pixels.size();
                },
            .Destroy =
                [this](u32 Texture) {
                    SizeBytes.erase(Texture);
                },
        };
    }
};

struct VideoTest {
    audio::AudioEngine Audio;
    FakeTextures Textures;
    std::vector<u8> Cooked;
    std::unique_ptr<runtime::UiVideoPlayers> Players;

    VideoTest() {
        REQUIRE(Audio.Initialize(audio::AudioEngineConfig{}));
        core::Result<cooker::CookedVideo> Video = cooker::CookVideoData(test::TwoColorsIvf, {}, core::Uuid{3u, 4u});
        REQUIRE(Video);
        Cooked = std::move(Video->ContainerBytes);
        Players = std::make_unique<runtime::UiVideoPlayers>(
            Audio,
            Textures.Make(),
            [this](std::string_view Key) -> core::Result<std::vector<u8>> {
                if (Key != "game://videos/two_colors") {
                    return core::Fail(core::ErrorCode::NotFound, "no such video");
                }
                return Cooked;
            }
        );
    }

    std::optional<ui::UiVideoFrame> Show(
        u64 Node,
        bool Loop = false,
        std::string_view Video = "game://videos/two_colors"
    ) {
        return Players->Show(
            ui::UiVideoShow{.NodeKey = Node, .Video = Video, .Loop = Loop, .FinishedAction = "tutorial.done"_id}
        );
    }

    void Mix(u32 Frames) {
        (void)Audio.ReadFrames(Frames, {});
    }
};

}  // namespace

TEST_CASE("A shown VideoNode plays its picture and sound until no Node shows it", "[video][runtime]") {
    VideoTest Test;
    const ui::UiVideoFrame Frame = Test.Show(1u).value_or(ui::UiVideoFrame{});
    REQUIRE(Frame.LumaTextureIndex != core::UiNoTexture);
    CHECK(Test.Textures.SizeBytes.at(Frame.LumaTextureIndex) == usize{64} * 64u);
    CHECK(Test.Textures.SizeBytes.at(Frame.Chroma.ChromaBlueTextureIndex) == usize{32} * 32u);
    CHECK(Test.Textures.SizeBytes.at(Frame.Chroma.ChromaRedTextureIndex) == usize{32} * 32u);
    CHECK(Test.Audio.GetStreamCount() == 1u);
    CHECK(Test.Players->EndFrame().empty());

    // The picture waits for the sound: no new upload until the mix reaches the next frame's time.
    (void)Test.Show(1u);
    CHECK(Test.Textures.Uploads.at(Frame.LumaTextureIndex) == 1u);
    Test.Mix(HalfSecondFrames);
    (void)Test.Show(1u);
    CHECK(Test.Textures.Uploads.at(Frame.LumaTextureIndex) == 2u);
    CHECK(Test.Players->EndFrame().empty());

    CHECK(Test.Players->EndFrame().empty());
    CHECK(Test.Players->GetPlayingCount() == 0u);
    CHECK(Test.Audio.GetStreamCount() == 0u);
    CHECK(Test.Textures.SizeBytes.empty());
}

TEST_CASE("A video that ends holds its picture and asks once for its FinishedAction", "[video][runtime]") {
    VideoTest Test;
    REQUIRE(Test.Show(1u).has_value());
    CHECK(Test.Players->EndFrame().empty());
    Test.Mix(3u * HalfSecondFrames);
    CHECK(Test.Show(1u).has_value());
    CHECK(Test.Players->EndFrame() == std::vector<core::StringId>{"tutorial.done"_id});
    CHECK(Test.Show(1u).has_value());
    CHECK(Test.Players->EndFrame().empty());
}

TEST_CASE("A looping video starts its picture over with its sound and never finishes", "[video][runtime]") {
    VideoTest Test;
    const ui::UiVideoFrame Frame = Test.Show(1u, true).value_or(ui::UiVideoFrame{});
    REQUIRE(Frame.LumaTextureIndex != core::UiNoTexture);
    Test.Mix(HalfSecondFrames + (HalfSecondFrames / 2u));
    (void)Test.Show(1u, true);
    const u32 BlueUploads = Test.Textures.Uploads.at(Frame.LumaTextureIndex);
    Test.Mix(HalfSecondFrames);
    (void)Test.Show(1u, true);
    CHECK(Test.Textures.Uploads.at(Frame.LumaTextureIndex) == BlueUploads + 1u);
    CHECK(Test.Players->EndFrame().empty());
}

TEST_CASE("A video that does not load draws nothing and stays quiet", "[video][runtime]") {
    VideoTest Test;
    CHECK_FALSE(Test.Show(1u, false, "game://videos/missing").has_value());
    CHECK_FALSE(Test.Show(1u, false, "game://videos/missing").has_value());
    CHECK(Test.Audio.GetStreamCount() == 0u);
    CHECK(Test.Textures.SizeBytes.empty());
    CHECK(Test.Players->EndFrame().empty());
}

#endif
