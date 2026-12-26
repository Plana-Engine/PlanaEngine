#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/VmdCooker.h"
#endif

#if defined(PLANA_HAS_COOKER)

namespace {

using namespace plana;

constexpr std::string_view CenterSjis = "\x83\x5a\x83\x93\x83\x5e\x81\x5b";  // センター
constexpr std::string_view LeftLegIkSjis = "\x8d\xb6\x91\xab\x82\x68\x82\x6a";  // 左足ＩＫ
constexpr std::string_view AaSjis = "\x82\xa0";  // あ
constexpr std::string_view BlinkSjis = "\x82\xdc\x82\xce\x82\xbd\x82\xab";  // まばたき
constexpr std::string_view SmileSjis = "\x8f\xce\x82\xa2";  // 笑い
constexpr std::string_view LongBoneSjis = "\x89\x45\x90\x6c\x8e\x77\x82\x50\x90\xe6\x95\xe2\x8f\x95\x82\x60\x82\x61";

constexpr f32 Pi = std::numbers::pi_v<f32>;

[[nodiscard]] std::string ToHex(std::string_view Bytes) {
    static constexpr std::string_view Digits = "0123456789abcdef";
    std::string Hex;
    for (const char Ch : Bytes) {
        const auto Byte = static_cast<u8>(Ch);
        Hex.push_back(Digits[Byte >> 4u]);
        Hex.push_back(Digits[Byte & 0x0Fu]);
    }
    return Hex;
}

[[nodiscard]] std::string MakeModelGltf() {
    const core::Json Gltf{
        {"asset", {{"version", "2.0"}}},
        {"nodes",
         core::Json::MakeArray({
             {{"name", "MmdRoot"}, {"children", {1, 3}}},
             {{"name", "Center"}, {"translation", {0.0, 0.64, 0.0}}, {"children", {2}}},
             {{"name", "mmd_2"}, {"translation", {0.08, -0.56, 0.0}}},
             {{"name", "mmd_3"}, {"translation", {0.0, 1.2, 0.0}}},
         })},
        {"skins", core::Json::MakeArray({{{"joints", {0, 1, 2, 3}}}})},
        {"meshes", core::Json::MakeArray({{{"weights", {0.0, 0.0, 0.0}}}})},
        {"extras",
         {{"mmd",
           {{"bones",
             core::Json::MakeArray({
                 {{"node", 1}, {"name_sjis", ToHex(CenterSjis)}},
                 {{"node", 2}, {"name_sjis", ToHex(LeftLegIkSjis)}},
                 {{"node", 3}, {"name_sjis", ToHex(LongBoneSjis)}},
             })},
            {"morphs",
             core::Json::MakeArray({
                 {{"name_sjis", ToHex(AaSjis)}, {"target", 0}},
                 {{"name_sjis", ToHex(BlinkSjis)}, {"target", 1}},
                 {{"name_sjis", ToHex(SmileSjis)}, {"target_weights", {{"0", 0.25}, {"2", 0.5}}}},
             })}}}}},
    };
    return core::ToCompactJsonText(Gltf);
}

class VmdWriter final {
public:
    VmdWriter() {
        Name("Vocaloid Motion Data 0002", 30);
        Name("test model", 20);
    }

    template <typename T>
    void Put(T Value) {
        const auto* const Raw = reinterpret_cast<const u8*>(&Value);
        Bytes.insert(Bytes.end(), Raw, Raw + sizeof(T));
    }
    void Name(std::string_view Text, usize Field) {
        for (usize Index = 0; Index < Field; ++Index) {
            Bytes.push_back(Index < Text.size() ? static_cast<u8>(Text[Index]) : u8{0});
        }
    }
    void Floats(std::initializer_list<f32> Values) {
        for (const f32 Value : Values) {
            Put(Value);
        }
    }

    void Bone(
        std::string_view NameSjis,
        u32 Frame,
        std::array<f32, 3> Position,
        std::array<f32, 4> Rotation,
        std::array<u8, 4> XCurve,
        std::array<u8, 2> PhysicsSwitch = {0, 0}
    ) {
        Name(NameSjis, 15);
        Put(Frame);
        Floats({Position[0], Position[1], Position[2], Rotation[0], Rotation[1], Rotation[2], Rotation[3]});
        // MMD writes the 16 curve bytes four times, each time one byte further, and then puts the bone's physics switch
        // over bytes 2 and 3.
        std::array<u8, 16> Curves{20, 20, 20, 20, 20, 20, 20, 20, 107, 107, 107, 107, 107, 107, 107, 107};
        for (usize Point = 0; Point < 4u; ++Point) {
            Curves[Point * 4u] = XCurve[Point];
        }
        std::array<u8, 64> Interp{};
        for (usize Row = 0; Row < 4u; ++Row) {
            std::ranges::copy(std::span(Curves).subspan(Row), Interp.begin() + static_cast<std::ptrdiff_t>(Row * 16u));
        }
        Interp[2] = PhysicsSwitch[0];
        Interp[3] = PhysicsSwitch[1];
        Bytes.insert(Bytes.end(), Interp.begin(), Interp.end());
    }
    void Morph(std::string_view NameSjis, u32 Frame, f32 Weight) {
        Name(NameSjis, 15);
        Put(Frame);
        Put(Weight);
    }
    void Camera(u32 Frame, f32 Distance, std::array<f32, 3> Target, std::array<f32, 3> Rotation, u32 Fov) {
        Put(Frame);
        Put(Distance);
        Floats({Target[0], Target[1], Target[2], Rotation[0], Rotation[1], Rotation[2]});
        for (usize Curve = 0; Curve < 6u; ++Curve) {
            Bytes.insert(Bytes.end(), {u8{20}, u8{107}, u8{20}, u8{107}});  // x1, x2, y1, y2: linear
        }
        Put(Fov);
        Put(u8{0});
    }
    void Light(u32 Frame, std::array<f32, 3> Color, std::array<f32, 3> Direction) {
        Put(Frame);
        Floats({Color[0], Color[1], Color[2], Direction[0], Direction[1], Direction[2]});
    }

    std::vector<u8> Bytes;
};

[[nodiscard]] std::vector<u8> MakeVmd() {
    VmdWriter W;
    const f32 Half = std::sqrt(0.5f);
    W.Put(u32{5});
    W.Bone(CenterSjis, 0, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {20, 20, 107, 107});
    W.Bone(CenterSjis, 30, {10.0f, 0.0f, 5.0f}, {0.0f, Half, 0.0f, Half}, {64, 0, 63, 127});
    W.Bone(LongBoneSjis.substr(0, 15), 0, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {20, 20, 107, 107});
    W.Bone(LongBoneSjis.substr(0, 15), 60, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {20, 20, 107, 107});
    W.Bone("NoSuchBone", 0, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {20, 20, 107, 107});
    W.Put(u32{3});
    W.Morph(AaSjis, 0, 0.5f);
    W.Morph(SmileSjis, 0, 0.0f);
    W.Morph(SmileSjis, 30, 1.0f);
    W.Put(u32{3});
    W.Camera(0, -45.0f, {0.0f, 10.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 30);
    W.Camera(30, -30.0f, {0.0f, 10.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 30);
    W.Camera(31, -30.0f, {5.0f, 10.0f, 2.0f}, {0.1f, 0.2f, 0.3f}, 40);
    W.Put(u32{1});
    W.Light(0, {1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f});
    W.Put(u32{0});  // Self shadow.
    W.Put(u32{2});
    for (const auto& [Frame, Enabled] : {std::pair<u32, u8>{0, 1}, std::pair<u32, u8>{60, 0}}) {
        W.Put(Frame);
        W.Put(u8{1});
        W.Put(u32{1});
        W.Name(LeftLegIkSjis, 20);
        W.Put(Enabled);
    }
    return W.Bytes;
}

[[nodiscard]] const asset::AnimationChannelBinaryDescription* FindChannel(
    const asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    std::string_view Target
) {
    for (const asset::AnimationChannelBinaryDescription& Channel : Clip.Channels) {
        if (Channel.TargetProperty == Property && Channel.TargetNameIndex < Clip.ChannelTargetNames.size() &&
            Clip.ChannelTargetNames[Channel.TargetNameIndex] == Target) {
            return &Channel;
        }
    }
    return nullptr;
}

[[nodiscard]] std::vector<f32> Sample(
    const asset::AnimationAssetData& Clip,
    const asset::AnimationChannelBinaryDescription& Channel,
    f32 Time
) {
    const u32 Stride = Channel.ValueArity;
    const std::span<const f32> Times(Clip.KeyframeTimes.data() + Channel.FirstTimeIndex, Channel.SampleCount);
    const auto Value = [&](u32 Frame, u32 Component) {
        return Clip.KeyframeValues[Channel.FirstValueIndex + (Frame * Stride) + Component];
    };
    std::vector<f32> Out(Stride);
    if (Channel.SampleCount == 1u || Time <= Times.front() || Time >= Times.back()) {
        const u32 Frame = (Channel.SampleCount == 1u || Time <= Times.front()) ? 0u : Channel.SampleCount - 1u;
        for (u32 Component = 0; Component < Stride; ++Component) {
            Out[Component] = Value(Frame, Component);
        }
        return Out;
    }
    const auto Upper = static_cast<u32>(std::distance(Times.begin(), std::ranges::upper_bound(Times, Time)));
    const u32 Next = std::clamp(Upper, 1u, Channel.SampleCount - 1u);
    const u32 Previous = Next - 1u;
    const f32 Span = Times[Next] - Times[Previous];
    const f32 Alpha = (Channel.Interpolation == asset::AnimationInterpolation::Step || Span <= 0.0f)
        ? 0.0f
        : (Time - Times[Previous]) / Span;
    if (Channel.TargetProperty == asset::AnimationTargetProperty::Rotation) {
        const glm::quat Qa(Value(Previous, 3u), Value(Previous, 0u), Value(Previous, 1u), Value(Previous, 2u));
        glm::quat Qb(Value(Next, 3u), Value(Next, 0u), Value(Next, 1u), Value(Next, 2u));
        if (glm::dot(Qa, Qb) < 0.0f) {
            Qb = -Qb;
        }
        const glm::quat Q = glm::normalize(glm::slerp(Qa, Qb, Alpha));
        return {Q.x, Q.y, Q.z, Q.w};
    }
    for (u32 Component = 0; Component < Stride; ++Component) {
        Out[Component] = Value(Previous, Component) + ((Value(Next, Component) - Value(Previous, Component)) * Alpha);
    }
    return Out;
}

[[nodiscard]] bool Near(f32 A, f32 B, f32 Tolerance = 2e-4f) {
    return std::abs(A - B) <= Tolerance;
}

}  // namespace

TEST_CASE("VMD motion bakes bones, morphs, camera cuts, light and IK keys onto a converted model", "[cooker][anim]") {
    const std::vector<u8> Vmd = MakeVmd();
    cooker::VmdCookOptions Options{};
    Options.ModelPrefix = "engine://models/test";
    const core::Result<cooker::BakedVmdMotion> Baked = cooker::BakeVmdMotion(Vmd, MakeModelGltf(), Options);
    if (!Baked) {
        FAIL(Baked.error().Message);
    }
    const asset::AnimationAssetData& Clip = Baked->Clip;
    CHECK(Clip.DurationSec == 2.0f);
    CHECK(Baked->Stats.BoneChannels == 2u);
    REQUIRE(Baked->Stats.UnmatchedBones.size() == 1u);
    CHECK(Baked->Stats.UnmatchedBones[0] == ToHex("NoSuchBone"));
    CHECK(Baked->Stats.KeptSamples < Baked->Stats.BakedSamples);

    SECTION("bone curves are exact at every tick, in the engine frame") {
        const asset::AnimationChannelBinaryDescription* const Move =
            FindChannel(Clip, asset::AnimationTargetProperty::Translation, "Center");
        const asset::AnimationChannelBinaryDescription* const Turn =
            FindChannel(Clip, asset::AnimationTargetProperty::Rotation, "Center");
        REQUIRE(Move != nullptr);
        REQUIRE(Turn != nullptr);
        CHECK(Move->TargetJointIndex == 1u);
        const std::vector<f32> Mid = Sample(Clip, *Move, 0.5f);
        CHECK(Near(Mid[0], 0.4f));
        CHECK(Near(Mid[1], 0.64f));
        CHECK(Near(Mid[2], -0.2f));
        const std::vector<f32> Quarter = Sample(Clip, *Move, 0.25f);
        CHECK(Quarter[0] / 0.8f < 0.2f);
        CHECK(Near(Quarter[2], -0.1f));
        // 45 degrees about MMD +Y is 45 degrees about engine -Y.
        const std::vector<f32> Q = Sample(Clip, *Turn, 0.5f);
        CHECK(Near(Q[1], -std::sin(Pi / 8.0f), 1e-3f));
        CHECK(Near(Q[3], std::cos(Pi / 8.0f), 1e-3f));
        CHECK(Near(Sample(Clip, *Move, 1.9f)[0], 0.8f));

        const asset::AnimationChannelBinaryDescription* const Long =
            FindChannel(Clip, asset::AnimationTargetProperty::Rotation, "mmd_3");
        REQUIRE(Long != nullptr);
        CHECK(Long->SampleCount == 1u);
        CHECK(FindChannel(Clip, asset::AnimationTargetProperty::Translation, "mmd_3") == nullptr);
    }

    SECTION("morphs drive every mesh target, group morphs through their weights") {
        const asset::AnimationChannelBinaryDescription* const Morphs =
            FindChannel(Clip, asset::AnimationTargetProperty::MorphWeights, "engine://models/test/mesh_0");
        REQUIRE(Morphs != nullptr);
        CHECK(Morphs->ValueArity == 3u);
        const std::vector<f32> Mid = Sample(Clip, *Morphs, 0.5f);
        CHECK(Near(Mid[0], 0.5f + (0.5f * 0.25f), 1e-3f));
        CHECK(Near(Mid[1], 0.0f, 1e-3f));
        CHECK(Near(Mid[2], 0.5f * 0.5f, 1e-3f));
    }

    SECTION("camera keys one frame apart become a cut") {
        REQUIRE(Clip.CutTimes.size() == 1u);
        const f32 Cut = 31.0f / 30.0f;
        CHECK(Near(Clip.CutTimes[0], Cut, 1e-6f));
        const asset::AnimationChannelBinaryDescription* const Camera =
            FindChannel(Clip, asset::AnimationTargetProperty::CameraOrbit, "camera");
        REQUIRE(Camera != nullptr);
        CHECK(Camera->ValueArity == asset::AnimationCameraOrbitArity);
        const std::vector<f32> Start = Sample(Clip, *Camera, 0.0f);
        CHECK(Near(Start[1], 0.8f));
        CHECK(Near(Start[6], 3.6f));  // Distance -45 MMD units in front of the model -> 3.6 m on -Z.
        CHECK(Near(Start[7], 30.0f));
        CHECK(Near(Sample(Clip, *Camera, 0.5f)[6], 3.0f));  // Linear dolly 3.6 m -> 2.4 m.
        const std::vector<f32> Before = Sample(Clip, *Camera, Cut - 0.004f);
        CHECK(Near(Before[0], 0.0f));
        CHECK(Near(Before[6], 2.4f));
        const std::vector<f32> After = Sample(Clip, *Camera, Cut);
        CHECK(Near(After[0], -0.4f));
        CHECK(Near(After[2], 0.16f));
        CHECK(Near(After[3], -0.1f));
        CHECK(Near(After[4], 0.2f));
        CHECK(Near(After[5], 0.3f));
        CHECK(Near(After[7], 40.0f));
    }

    SECTION("light and IK keys") {
        const asset::AnimationChannelBinaryDescription* const Color =
            FindChannel(Clip, asset::AnimationTargetProperty::EntityField, "DirectionalLight.color");
        const asset::AnimationChannelBinaryDescription* const Sun =
            FindChannel(Clip, asset::AnimationTargetProperty::EntityField, "Transform.rotation");
        REQUIRE(Color != nullptr);
        REQUIRE(Sun != nullptr);
        CHECK(Sample(Clip, *Color, 1.0f) == std::vector<f32>{1.0f, 0.0f, 0.0f});
        const std::vector<f32> Rotation = Sample(Clip, *Sun, 1.0f);
        REQUIRE(Rotation.size() == 4u);
        const core::Vec3 Forward = core::Quat{Rotation[0], Rotation[1], Rotation[2], Rotation[3]} * core::Axis::Forward;
        CHECK(Near(Forward.y, -1.0f));
        const asset::AnimationChannelBinaryDescription* const Ik =
            FindChannel(Clip, asset::AnimationTargetProperty::IkEnabled, "mmd_2");
        REQUIRE(Ik != nullptr);
        CHECK(Ik->Interpolation == asset::AnimationInterpolation::Step);
        CHECK(Ik->TargetJointIndex == 2u);
        CHECK(Sample(Clip, *Ik, 1.99f)[0] == 1.0f);
        CHECK(Sample(Clip, *Ik, 2.0f)[0] == 0.0f);
    }
}

TEST_CASE("The physics switch of a VMD bone key changes no curve", "[cooker][anim]") {
    const f32 Half = std::sqrt(0.5f);
    constexpr std::array<u8, 2> PhysicsOn{0x00, 0x00};
    constexpr std::array<u8, 2> PhysicsOff{0x63, 0x0F};
    for (const std::array<u8, 2>& Switch : {PhysicsOn, PhysicsOff}) {
        CAPTURE(Switch[0]);
        VmdWriter W;
        W.Put(u32{2});
        W.Bone(CenterSjis, 0, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {20, 20, 107, 107}, Switch);
        W.Bone(CenterSjis, 30, {0.0f, 0.0f, 5.0f}, {0.0f, Half, 0.0f, Half}, {20, 20, 107, 107}, Switch);
        for (i32 EmptySection = 0; EmptySection < 5; ++EmptySection) {
            W.Put(u32{0});
        }
        const core::Result<cooker::BakedVmdMotion> Baked =
            cooker::BakeVmdMotion(W.Bytes, MakeModelGltf(), cooker::VmdCookOptions{});
        REQUIRE(Baked);
        const asset::AnimationChannelBinaryDescription* const Move =
            FindChannel(Baked->Clip, asset::AnimationTargetProperty::Translation, "Center");
        const asset::AnimationChannelBinaryDescription* const Turn =
            FindChannel(Baked->Clip, asset::AnimationTargetProperty::Rotation, "Center");
        REQUIRE(Move != nullptr);
        REQUIRE(Turn != nullptr);
        // All curves are linear, so a quarter of the time is a quarter of the way.
        CHECK(Near(Sample(Baked->Clip, *Move, 0.25f)[2], -0.1f));
        CHECK(Near(Sample(Baked->Clip, *Turn, 0.25f)[3], std::cos(Pi / 16.0f), 1e-3f));
    }
}

TEST_CASE("VMD bone held at a turned pose keeps one rotation key", "[cooker][anim]") {
    VmdWriter W;
    const std::array<f32, 4> Turned{0.18257418f, 0.36514837f, 0.5477226f, 0.73029673f};
    W.Put(u32{2});
    W.Bone(CenterSjis, 0, {0.0f, 0.0f, 0.0f}, Turned, {20, 20, 107, 107});
    W.Bone(CenterSjis, 60, {0.0f, 0.0f, 0.0f}, Turned, {20, 20, 107, 107});
    for (i32 EmptySection = 0; EmptySection < 5; ++EmptySection) {
        W.Put(u32{0});
    }
    const core::Result<cooker::BakedVmdMotion> Baked =
        cooker::BakeVmdMotion(W.Bytes, MakeModelGltf(), cooker::VmdCookOptions{});
    REQUIRE(Baked);
    const asset::AnimationChannelBinaryDescription* const Turn =
        FindChannel(Baked->Clip, asset::AnimationTargetProperty::Rotation, "Center");
    REQUIRE(Turn != nullptr);
    CHECK(Turn->SampleCount == 1u);
}

TEST_CASE("VMD cook writes a loadable clip with its cut list", "[cooker][anim]") {
    const std::filesystem::path Directory = test::MakeUniqueTemporaryPath("plana_vmd_cook");
    std::filesystem::create_directories(Directory);
    const std::filesystem::path VmdPath = Directory / "dance.vmd";
    const std::filesystem::path ModelPath = Directory / "test.gltf";
    {
        const std::vector<u8> Vmd = MakeVmd();
        std::ofstream(VmdPath, std::ios::binary)
            .write(reinterpret_cast<const char*>(Vmd.data()), static_cast<std::streamsize>(Vmd.size()));
        std::ofstream(ModelPath) << MakeModelGltf();
    }
    const std::filesystem::path Cooked = Directory / "cooked";
    const core::Result<cooker::VmdCookSummary> Summary =
        cooker::CookVmdFile(VmdPath.string(), ModelPath.string(), Cooked.string());
    if (!Summary) {
        FAIL(Summary.error().Message);
    }
    CHECK(Summary->LogicalKey == "engine://motions/dance.vmd");
    CHECK(Summary->CutTimes.size() == 1u);

    platform::VirtualFileSystem Vfs;
    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Directory.string();
    Vfs.Initialize(VfsConfig);
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    {
        asset::AssetManager Assets;
        REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
        const asset::AnimationLease Handle = Assets.LoadAnimationSync("engine://motions/dance.vmd");
        const asset::AnimationAssetPtr Clip = Assets.GetAnimation(Handle.Get());
        REQUIRE(Clip != nullptr);
        CHECK(Clip->ClipName == "dance");
        CHECK(Clip->DurationSec == 2.0f);
        CHECK(Clip->CutTimes == Summary->CutTimes);
        CHECK(std::ranges::any_of(Clip->Channels, [](const asset::AnimationChannelBinaryDescription& Channel) {
            return Channel.TargetProperty == asset::AnimationTargetProperty::CameraOrbit;
        }));
        Assets.Shutdown();
    }
    Jobs.Shutdown();
    std::error_code Ec;
    std::filesystem::remove_all(Directory, Ec);
}

TEST_CASE("Cooker CLI cooks a VMD whose path has Japanese characters", "[cooker][anim]") {
#if defined(_WIN32)
    CHECK(GetACP() == CP_UTF8);
#endif
    const std::filesystem::path Directory =
        test::MakeUniqueTemporaryPath("plana_vmd_utf8") / std::filesystem::path(u8"モーション");
    std::filesystem::create_directories(Directory);
    const std::filesystem::path VmdPath = Directory / std::filesystem::path(u8"ダンス.vmd");
    const std::filesystem::path ModelPath = Directory / std::filesystem::path(u8"モデル.gltf");
    {
        const std::vector<u8> Vmd = MakeVmd();
        std::ofstream(VmdPath, std::ios::binary)
            .write(reinterpret_cast<const char*>(Vmd.data()), static_cast<std::streamsize>(Vmd.size()));
        std::ofstream(ModelPath) << MakeModelGltf();
    }
    const auto Utf8 = [](const std::filesystem::path& Path) {
        const std::u8string Text = Path.generic_u8string();
        return std::string(reinterpret_cast<const char*>(Text.data()), Text.size());
    };
    const std::string Input = Utf8(VmdPath);
    const std::string Model = Utf8(ModelPath);
    const std::string Output = Utf8(Directory / "cooked");
    const std::array<std::string_view, 8>
        Args{"--input", Input, "--model", Model, "--output", Output, "--prefix", "engine://motions/dance.vmd"};
    CHECK(cooker::RunCookerCli(Args) == 0);
    CHECK(std::filesystem::exists(Directory / "cooked" / "asset_manifest.json"));
    std::error_code Ec;
    std::filesystem::remove_all(Directory.parent_path(), Ec);
}

TEST_CASE("VMD cooker rejects a model without the converter's rig table", "[cooker][anim]") {
    const core::Result<cooker::BakedVmdMotion> Baked =
        cooker::BakeVmdMotion(MakeVmd(), R"({"asset":{"version":"2.0"}})");
    REQUIRE_FALSE(Baked);
    CHECK(Baked.error().Message.find("extras.mmd") != std::string::npos);
    const std::vector<u8> Full = MakeVmd();
    const std::vector<u8> Truncated(Full.begin(), Full.begin() + 40);
    const core::Result<cooker::BakedVmdMotion> TruncatedBake = cooker::BakeVmdMotion(Truncated, MakeModelGltf());
    REQUIRE_FALSE(TruncatedBake);
    CHECK(TruncatedBake.error().Code == core::ErrorCode::InvalidData);
}

TEST_CASE("VMD sections are read to their exact size and a cut-off one is named", "[cooker][anim]") {
    // A motion that parses fails next on the model, so "not valid glTF JSON" means the VMD bytes were accepted.
    const auto Bake = [](const VmdWriter& Writer) {
        return cooker::BakeVmdMotion(Writer.Bytes, "not json");
    };
    const auto ExpectParsed = [&](const VmdWriter& Writer) {
        const core::Result<cooker::BakedVmdMotion> Baked = Bake(Writer);
        REQUIRE_FALSE(Baked);
        CHECK(Baked.error().Message == "model is not valid glTF JSON");
    };
    const auto ExpectFails = [&](const VmdWriter& Writer, std::string_view MessagePart) {
        const core::Result<cooker::BakedVmdMotion> Baked = Bake(Writer);
        REQUIRE_FALSE(Baked);
        CHECK(Baked.error().Code == core::ErrorCode::InvalidData);
        INFO(Baked.error().Message);
        CHECK(Baked.error().Message.find(MessagePart) != std::string::npos);
    };

    VmdWriter ExactFit;
    ExactFit.Put(u32{1});
    ExactFit.Bone(CenterSjis, 0, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {20, 20, 107, 107});
    ExpectParsed(ExactFit);

    VmdWriter NotANumber;
    NotANumber.Put(u32{1});
    NotANumber.Bone(
        CenterSjis,
        0,
        {std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {20, 20, 107, 107}
    );
    ExpectFails(NotANumber, "not a number");

    for (u32 EmptySections = 1; EmptySections <= 5u; ++EmptySections) {
        VmdWriter Cut;
        for (u32 Section = 0; Section < EmptySections; ++Section) {
            Cut.Put(u32{0});
        }
        Cut.Put(u16{1});
        ExpectFails(Cut, "truncated section count");
    }

    VmdWriter Shadow;
    for (u32 Section = 0; Section < 4u; ++Section) {
        Shadow.Put(u32{0});
    }
    Shadow.Put(u32{1});
    Shadow.Name(std::string(9, '\xff'), 9);
    Shadow.Put(u32{0});
    ExpectParsed(Shadow);

    VmdWriter IkStates;
    for (u32 Section = 0; Section < 5u; ++Section) {
        IkStates.Put(u32{0});
    }
    IkStates.Put(u32{1});
    IkStates.Put(u32{0});
    IkStates.Put(u8{1});
    IkStates.Put(u32{5});
    ExpectFails(IkStates, "truncated IK states");

    cooker::VmdCookOptions ZeroRate{};
    ZeroRate.SampleRateHz = 0.0f;
    const core::Result<cooker::BakedVmdMotion> Zero = cooker::BakeVmdMotion(MakeVmd(), MakeModelGltf(), ZeroRate);
    REQUIRE_FALSE(Zero);
    CHECK(Zero.error().Message == "sample rate must be 1..1000 Hz");
}

TEST_CASE("A VMD whose last key is more than a day in is refused", "[cooker][anim]") {
    // From this frame on, a frame number does not survive the way to f32 seconds and back.
    constexpr u32 FarFrame = 7864328;
    for (const u32 LastFrame : {FarFrame, std::numeric_limits<u32>::max()}) {
        VmdWriter Motion;
        Motion.Put(u32{0});
        Motion.Put(u32{0});
        Motion.Put(u32{3});
        for (const u32 Frame : {0u, LastFrame - 1u, LastFrame}) {
            Motion.Put(Frame);
            Motion.Floats({-45.0f, 0.0f, 10.0f, 0.0f, 0.0f, 0.0f, 0.0f});
            for (u32 Point = 0; Point < 24u; ++Point) {
                Motion.Put(u8{20});
            }
            Motion.Put(u32{30});
            Motion.Put(u8{0});
        }
        const core::Result<cooker::BakedVmdMotion> Baked = cooker::BakeVmdMotion(Motion.Bytes, MakeModelGltf());
        REQUIRE_FALSE(Baked);
        CHECK(Baked.error().Message.find(std::format("frame {}", LastFrame)) != std::string::npos);
    }
}

TEST_CASE("VMD joint indices follow the skeleton order the glTF cooker writes", "[cooker][anim]") {
    // A node between the root and Center that no skin lists: the glTF cooker makes it a joint and switches to
    // parent-before-child order (root, Gap, Center, mmd_2, mmd_3), so Center is joint 2, not its skins[0] slot 1.
    core::Json Gltf = plana::test::ParseJsonText(MakeModelGltf());
    Gltf["nodes"][0]["children"] = {4, 3};
    Gltf["nodes"].PushBack({{"name", "Gap"}, {"children", {1}}});
    const core::Result<cooker::BakedVmdMotion> Baked = cooker::BakeVmdMotion(MakeVmd(), core::ToCompactJsonText(Gltf));
    if (!Baked) {
        FAIL(Baked.error().Message);
    }
    const asset::AnimationChannelBinaryDescription* const Move =
        FindChannel(Baked->Clip, asset::AnimationTargetProperty::Translation, "Center");
    const asset::AnimationChannelBinaryDescription* const Long =
        FindChannel(Baked->Clip, asset::AnimationTargetProperty::Rotation, "mmd_3");
    REQUIRE(Move != nullptr);
    REQUIRE(Long != nullptr);
    CHECK(Move->TargetJointIndex == 2u);
    CHECK(Long->TargetJointIndex == 4u);
}

TEST_CASE("VMD motion of a root joint takes the glTF cooker's turn to the engine's forward", "[cooker][anim]") {
    // Without MmdRoot in the skin, Center has no joint above it: the glTF cooker turned its bind pose 180 degrees
    // about +Y (glTF +Z front to engine -Z front), so its baked motion is turned the same way.
    core::Json Gltf = plana::test::ParseJsonText(MakeModelGltf());
    Gltf["skins"][0]["joints"] = {1, 2, 3};
    const core::Result<cooker::BakedVmdMotion> Baked = cooker::BakeVmdMotion(MakeVmd(), core::ToCompactJsonText(Gltf));
    if (!Baked) {
        FAIL(Baked.error().Message);
    }
    const asset::AnimationChannelBinaryDescription* const Move =
        FindChannel(Baked->Clip, asset::AnimationTargetProperty::Translation, "Center");
    const asset::AnimationChannelBinaryDescription* const Turn =
        FindChannel(Baked->Clip, asset::AnimationTargetProperty::Rotation, "Center");
    REQUIRE(Move != nullptr);
    REQUIRE(Turn != nullptr);
    // Midpoint: glTF (0.4, 0.64, -0.2) turned to (-0.4, 0.64, 0.2).
    const std::vector<f32> Mid = Sample(Baked->Clip, *Move, 0.5f);
    CHECK(Near(Mid[0], -0.4f));
    CHECK(Near(Mid[1], 0.64f));
    CHECK(Near(Mid[2], 0.2f));
    // 45 degrees about glTF -Y after the half turn about +Y: 135 degrees about +Y.
    const std::vector<f32> Q = Sample(Baked->Clip, *Turn, 0.5f);
    CHECK(Near(std::abs(Q[1]), std::sin(Pi * 3.0f / 8.0f), 1e-3f));
    CHECK(Near(std::abs(Q[3]), std::cos(Pi * 3.0f / 8.0f), 1e-3f));
    CHECK(Q[1] * Q[3] > 0.0f);
}

TEST_CASE("VMD cooker refuses malformed rig entries with an error naming the entry", "[cooker][anim]") {
    struct BrokenCase {
        std::string_view Expected;
        void (*Break)(core::Json& Gltf);
    };
    const std::array<BrokenCase, 8> Cases{{
        {.Expected = "translation",
         .Break =
             [](core::Json& Gltf) {
                 Gltf["nodes"][1]["translation"] = {"x", 0.64, 0.0};
             }},
        {.Expected = "name",
         .Break =
             [](core::Json& Gltf) {
                 Gltf["nodes"][2]["name"] = 12;
             }},
        {.Expected = "morphs[0]",
         .Break =
             [](core::Json& Gltf) {
                 Gltf["extras"]["mmd"]["morphs"][0]["target"] = -1;
             }},
        {.Expected = "\"0abc\"",
         .Break =
             [](core::Json& Gltf) {
                 Gltf["extras"]["mmd"]["morphs"][2]["target_weights"] = {{"0abc", 0.25}};
             }},
        {.Expected = "\"\"",
         .Break =
             [](core::Json& Gltf) {
                 Gltf["extras"]["mmd"]["morphs"][2]["target_weights"] = {{"", 0.25}};
             }},
        {.Expected = "must be an object",
         .Break =
             [](core::Json& Gltf) {
                 Gltf["extras"]["mmd"]["morphs"][2]["target_weights"] = 5;
             }},
        {.Expected = "finite",
         .Break =
             [](core::Json& Gltf) {
                 Gltf["extras"]["mmd"]["morphs"][2]["target_weights"] = {{"2", "heavy"}};
             }},
        {.Expected = "morphs[3]", .Break = [](core::Json& Gltf) {
             Gltf["extras"]["mmd"]["morphs"].PushBack({{"name_sjis", 7}});
         }},
    }};
    for (const BrokenCase& Case : Cases) {
        core::Json Gltf = plana::test::ParseJsonText(MakeModelGltf());
        Case.Break(Gltf);
        const core::Result<cooker::BakedVmdMotion> Baked =
            cooker::BakeVmdMotion(MakeVmd(), core::ToCompactJsonText(Gltf));
        REQUIRE_FALSE(Baked);
        CHECK(Baked.error().Message.find(Case.Expected) != std::string::npos);
    }
}

#endif
