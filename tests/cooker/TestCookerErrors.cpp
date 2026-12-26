#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/asset/AssetManager.h"
#include "plana/asset/AssetTypes.h"
#include "plana/cooker/AudioCooker.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/cooker/VmdCooker.h"
#include "plana/platform/FileUtility.h"
#endif

#if defined(PLANA_HAS_COOKER)
namespace {

using namespace plana;

template <typename ValueType>
void CheckFails(const core::Result<ValueType>& Result, core::ErrorCode Code, std::string_view MessagePart) {
    REQUIRE_FALSE(Result);
    CHECK(Result.error().Code == Code);
    INFO(Result.error().Message);
    CHECK(Result.error().Message.find(MessagePart) != std::string::npos);
}

core::Result<cooker::CookerCliOptions> Parse(std::vector<std::string_view> Args) {
    return cooker::ParseCookerArgs(Args);
}

void WriteFile(const std::filesystem::path& Path, std::string_view Text) {
    std::ofstream Out(Path, std::ios::binary);
    Out << Text;
}

// One triangle; Primitives and Extra (more top-level members, each ending in a comma) vary the file.
void WriteTriangleGltf(
    const std::filesystem::path& Directory,
    std::string_view Primitives = R"([{"attributes": {"POSITION": 0}, "indices": 1}])",
    std::string_view Extra = "",
    u16 LastIndex = 2u
) {
    const std::array<float, 9> Positions{0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    const std::array<u16, 4> Indices{0u, 1u, LastIndex, 0u};
    {
        std::ofstream Out(Directory / "triangle.bin", std::ios::binary);
        Out.write(reinterpret_cast<const char*>(Positions.data()), sizeof(Positions));
        Out.write(reinterpret_cast<const char*>(Indices.data()), sizeof(Indices));
    }
    WriteFile(
        Directory / "triangle.gltf",
        std::format(
            R"({{"asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}], {}
                "nodes": [{{"name": "Tri", "mesh": 0}}], "meshes": [{{"primitives": {}}}],
                "buffers": [{{"uri": "triangle.bin", "byteLength": 44}}],
                "bufferViews": [{{"buffer": 0, "byteOffset": 0, "byteLength": 36}},
                                {{"buffer": 0, "byteOffset": 36, "byteLength": 6}}],
                "accessors": [{{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                               "min": [0, 0, 0], "max": [1, 1, 0]}},
                              {{"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}},
                              {{"bufferView": 0, "componentType": 5126, "count": 3, "type": "SCALAR"}}]}})",
            Extra,
            Primitives
        )
    );
}

std::vector<u8> SilentWav(u32 FrameCount = 0u) {
    std::vector<u8> Bytes;
    const auto PutText = [&](std::string_view Text) {
        Bytes.insert(Bytes.end(), Text.begin(), Text.end());
    };
    const auto PutU32 = [&](u32 Value) {
        for (u32 Shift = 0; Shift < 32u; Shift += 8u) {
            Bytes.push_back(static_cast<u8>(Value >> Shift));
        }
    };
    const auto PutU16 = [&](u32 Value) {
        Bytes.push_back(static_cast<u8>(Value));
        Bytes.push_back(static_cast<u8>(Value >> 8u));
    };
    PutText("RIFF");
    PutU32(36u + (FrameCount * 2u));
    PutText("WAVEfmt ");
    PutU32(16u);
    PutU16(1u);
    PutU16(1u);
    PutU32(48000u);
    PutU32(96000u);
    PutU16(2u);
    PutU16(16u);
    PutText("data");
    PutU32(FrameCount * 2u);
    Bytes.resize(Bytes.size() + (usize{FrameCount} * 2u), 0u);
    return Bytes;
}

}  // namespace

TEST_CASE("Cooker command line reads every option and names a bad one", "[cooker][cli]") {
    const core::Result<cooker::CookerCliOptions> Full = Parse({
        "--input",
        "models",
        "-o",
        "out",
        "--prefix",
        "engine://models/x",
        "--model",
        "m.gltf",
        "--model-prefix",
        "engine://models/m",
        "--no-lods",
        "--no-mips",
        "--force",
        "--json",
    });
    REQUIRE(Full);
    CHECK(Full->InputPath == "models");
    CHECK(Full->OutputCookedDirectory == "out");
    CHECK(Full->LogicalPrefix == "engine://models/x");
    CHECK(Full->ModelPath == "m.gltf");
    CHECK(Full->ModelPrefix == "engine://models/m");
    CHECK_FALSE(Full->GenerateLods);
    CHECK_FALSE(Full->GenerateMipmaps);
    CHECK(Full->ForceRecook);
    CHECK(Full->PrintJson);
    CHECK_FALSE(Full->ShowHelp);

    const core::Result<cooker::CookerCliOptions> Short = Parse({"-i", "a.gltf"});
    REQUIRE(Short);
    CHECK(Short->InputPath == "a.gltf");
    CHECK(Short->OutputCookedDirectory == "content/cooked");
    CHECK(Short->GenerateLods);
    CHECK_FALSE(Short->PrintJson);

    const core::Result<cooker::CookerCliOptions> Help = Parse({"--json", "-h", "--bogus"});
    REQUIRE(Help);
    CHECK(Help->ShowHelp);
    CHECK(Help->PrintJson);

    CheckFails(Parse({"--input", "a.gltf", "--bogus"}), core::ErrorCode::InvalidData, "Unknown option: '--bogus'");
    CheckFails(Parse({"--input"}), core::ErrorCode::InvalidData, "Missing value for '--input'");
    CheckFails(Parse({"-i", "a.gltf", "--model-prefix"}), core::ErrorCode::InvalidData, "'--model-prefix'");
    CheckFails(Parse({"--force"}), core::ErrorCode::InvalidData, "--input <FILE|DIR> is required");
    CheckFails(Parse({}), core::ErrorCode::InvalidData, "--input <FILE|DIR> is required");
    CheckFails(
        Parse({"-i", "bin", "--package", "demo"}),
        core::ErrorCode::InvalidData,
        "--package needs --game-source"
    );
    CheckFails(
        Parse({"-i", "bin", "--package", "demo", "--game-source", "games/demo"}),
        core::ErrorCode::InvalidData,
        "--package needs --output"
    );
}

TEST_CASE("Image decoding and texture cooking fail with the reason", "[cooker][texture]") {
    CheckFails(cooker::DecodeImageBytes({}), core::ErrorCode::InvalidData, "empty");
    const std::array<u8, 4> Garbage{1u, 2u, 3u, 4u};
    const core::Result<cooker::DecodedImageRgba> Undecodable = cooker::DecodeImageBytes(Garbage);
    REQUIRE_FALSE(Undecodable);
    CHECK(Undecodable.error().Message != "stbi_load_from_memory failed");

    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_image");
    CheckFails(
        cooker::DecodeImageFile((Temporary.Path / "missing.png").string()),
        core::ErrorCode::IoFailed,
        "Could not open image file"
    );
    WriteFile(Temporary.Path / "empty.png", "");
    CheckFails(
        cooker::DecodeImageFile((Temporary.Path / "empty.png").string()),
        core::ErrorCode::InvalidData,
        "Image file is empty"
    );

    CheckFails(
        cooker::CookDecodedTexture({}, cooker::TextureSemantic::BaseColorSrgb, core::Uuid{}),
        core::ErrorCode::InvalidData,
        "zero-sized"
    );
    const cooker::DecodedImageRgba Short{.Width = 2, .Height = 2, .PixelsRgba8 = {1u, 2u, 3u}};
    CheckFails(
        cooker::CookDecodedTexture(Short, cooker::TextureSemantic::LinearData, core::Uuid{}),
        core::ErrorCode::InvalidData,
        "size mismatch"
    );
    CheckFails(
        cooker::CookTextureFromBytes({}, cooker::TextureSemantic::LinearData, core::Uuid{}),
        core::ErrorCode::InvalidData,
        "empty"
    );

    const std::string Out = (Temporary.Path / "cooked").string();
    CheckFails(
        cooker::CookImageFile((Temporary.Path / "missing.png").string(), Out, "", true, false),
        core::ErrorCode::IoFailed,
        "cannot open image"
    );
    WriteFile(Temporary.Path / "bad.png", "not a png");
    const core::Result<cooker::ImageCookSummary> Bad =
        cooker::CookImageFile((Temporary.Path / "bad.png").string(), Out, "", true, false);
    REQUIRE_FALSE(Bad);
    CHECK(Bad.error().Code == core::ErrorCode::InvalidData);
    CHECK(Bad.error().Message.find("bad.png: ") != std::string::npos);
}

TEST_CASE("The missing part of a cut-off picture is black, not whatever the memory held", "[cooker][texture]") {
    constexpr usize Size = 64;
    std::vector<u8> Tga(18, 0u);
    Tga[2] = 2u;  // Uncompressed RGB.
    Tga[12] = static_cast<u8>(Size);
    Tga[14] = static_cast<u8>(Size);
    Tga[16] = 24u;
    Tga.insert(Tga.end(), Size, 200u);
    const core::Result<cooker::DecodedImageRgba> Image = cooker::DecodeImageBytes(Tga);
    REQUIRE(Image);
    REQUIRE(Image->PixelsRgba8.size() == Size * Size * 4u);
    CHECK(std::ranges::all_of(Image->PixelsRgba8, [](u8 Channel) {
        return Channel == 0u || Channel == 200u || Channel == 255u;
    }));
}

TEST_CASE("Audio decoding and cooking fail with the reason", "[cooker][audio]") {
    CheckFails(cooker::DecodeAudioSource({}, ".wav"), core::ErrorCode::InvalidData, "audio file is empty");
    const std::array<u8, 8> Garbage{1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    CheckFails(cooker::DecodeAudioSource(Garbage, ".OGG"), core::ErrorCode::InvalidData, "OGG Vorbis");
    CheckFails(cooker::DecodeAudioSource(Garbage, ".wav"), core::ErrorCode::InvalidData, "unsupported or corrupt");
    CheckFails(cooker::DecodeAudioSource(SilentWav(), ".wav"), core::ErrorCode::InvalidData, "decoded to no samples");

    const cooker::DecodedAudio ThreeChannels{.Channels = 3, .Samples = {0.0f, 0.0f, 0.0f}};
    CheckFails(cooker::CookAudioData(ThreeChannels, core::Uuid{}), core::ErrorCode::InvalidData, "got 3 channels");
    CheckFails(cooker::CookAudioData({}, core::Uuid{}), core::ErrorCode::InvalidData, "1 or 2 channel");

    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_audio");
    const std::string Out = (Temporary.Path / "cooked").string();
    CheckFails(
        cooker::CookAudioFile((Temporary.Path / "missing.wav").string(), Out),
        core::ErrorCode::IoFailed,
        "cannot open audio source"
    );
    CheckFails(
        cooker::CookAudioFile((Temporary.Path / "missing.wav").string(), Out, {.LogicalKey = "music/x"}),
        core::ErrorCode::InvalidData,
        "content root"
    );
    WriteFile(Temporary.Path / "bad.wav", "not audio at all");
    const core::Result<cooker::AudioCookSummary> Bad =
        cooker::CookAudioFile((Temporary.Path / "bad.wav").string(), Out);
    REQUIRE_FALSE(Bad);
    CHECK(Bad.error().Message.find("bad.wav: ") != std::string::npos);
}

TEST_CASE("A cook names the cooked file or manifest it cannot write", "[cooker][audio]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_write");
    const std::vector<u8> Wav = SilentWav(480u);
    const std::filesystem::path Source = Temporary.Path / "tone.wav";
    WriteFile(Source, std::string_view(reinterpret_cast<const char*>(Wav.data()), Wav.size()));

    const std::filesystem::path FileNotFolder = Temporary.Path / "not_a_folder";
    WriteFile(FileNotFolder, "x");
    CheckFails(
        cooker::CookAudioFile(Source.string(), FileNotFolder.string()),
        core::ErrorCode::IoFailed,
        "failed writing cooked file"
    );

    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    std::filesystem::create_directories(Cooked / "asset_manifest.json");
    WriteFile(Cooked / "asset_manifest.json" / "keep.txt", "x");
    CheckFails(
        cooker::CookAudioFile(Source.string(), Cooked.string()),
        core::ErrorCode::IoFailed,
        "failed writing manifest"
    );
}

TEST_CASE("A glTF cook names the cooked file or manifest it cannot write", "[cooker]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_gltf_write");
    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}])",
        R"("materials": [{"name": "Red"}],)"
    );
    const std::string Source = (Temporary.Path / "triangle.gltf").string();
    const cooker::GltfCookOptions Options{.GenerateLods = false, .GenerateMipmaps = false};

    const std::filesystem::path FileNotFolder = Temporary.Path / "not_a_folder";
    WriteFile(FileNotFolder, "x");
    CheckFails(
        cooker::CookGltfFile(Source, FileNotFolder.string(), Options),
        core::ErrorCode::IoFailed,
        "Failed writing cooked file"
    );
    WriteTriangleGltf(Temporary.Path);
    CheckFails(
        cooker::CookGltfFile(Source, FileNotFolder.string(), Options),
        core::ErrorCode::IoFailed,
        "default material: Failed writing cooked file"
    );

    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    std::filesystem::create_directories(Cooked / "asset_manifest.json");
    WriteFile(Cooked / "asset_manifest.json" / "keep.txt", "x");
    CheckFails(
        cooker::CookGltfFile(Source, Cooked.string(), Options),
        core::ErrorCode::IoFailed,
        "Failed writing asset_manifest.json"
    );
}

TEST_CASE("Cooking into a folder whose manifest is damaged fails and leaves the manifest alone", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_damaged_manifest");
    WriteTriangleGltf(Temporary.Path);
    const std::vector<u8> Wav = SilentWav(16u);
    WriteFile(Temporary.Path / "tone.wav", std::string_view(reinterpret_cast<const char*>(Wav.data()), Wav.size()));
    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    const std::filesystem::path Manifest = Cooked / "asset_manifest.json";
    std::filesystem::create_directories(Cooked);
    WriteFile(Manifest, R"({"assets": {"engine://models/other/mesh_0")");
    const std::uintmax_t SizeBefore = std::filesystem::file_size(Manifest);

    CheckFails(
        cooker::CookGltfFile((Temporary.Path / "triangle.gltf").string(), Cooked.string(), {.GenerateLods = false}),
        core::ErrorCode::InvalidData,
        "is not valid JSON"
    );
    CheckFails(
        cooker::CookAudioFile((Temporary.Path / "tone.wav").string(), Cooked.string()),
        core::ErrorCode::InvalidData,
        "is not valid JSON"
    );
    CHECK(std::filesystem::file_size(Manifest) == SizeBefore);
}

TEST_CASE("Cooks running at the same time all end up in the manifest", "[cooker]") {
    constexpr usize CookCount = 16;
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_parallel");
    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    std::vector<std::string> Sources;
    for (usize Index = 0; Index < CookCount; ++Index) {
        const std::vector<u8> Wav = SilentWav(static_cast<u32>(480u + Index));
        Sources.push_back((Temporary.Path / std::format("tone_{}.wav", Index)).string());
        WriteFile(Sources.back(), std::string_view(reinterpret_cast<const char*>(Wav.data()), Wav.size()));
    }

    std::vector<u8> Succeeded(CookCount, 0u);
    {
        std::vector<std::jthread> Threads;
        Threads.reserve(CookCount);
        for (usize Index = 0; Index < CookCount; ++Index) {
            Threads.emplace_back([&, Index] {
                const cooker::AudioCookOptions Options{
                    .LogicalKey = std::format("engine://music/tone_{}", Index),
                };
                Succeeded[Index] = cooker::CookAudioFile(Sources[Index], Cooked.string(), Options) ? 1u : 0u;
            });
        }
    }
    CHECK(std::ranges::count(Succeeded, u8{1u}) == static_cast<std::ptrdiff_t>(CookCount));

    std::ifstream In(Cooked / "asset_manifest.json");
    const std::string Text{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    for (usize Index = 0; Index < CookCount; ++Index) {
        CAPTURE(Index);
        CHECK(Text.contains(std::format("\"engine://music/tone_{}\"", Index)));
    }
}

TEST_CASE("Cooking a model again drops the assets it no longer has and keeps other models", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_recook_drops");
    const std::string Source = (Temporary.Path / "triangle.gltf").string();
    const std::string Out = (Temporary.Path / "cooked").string();
    const auto Cook = [&](const char* Prefix, std::string_view ClipName) {
        WriteTriangleGltf(
            Temporary.Path,
            R"([{"attributes": {"POSITION": 0}, "indices": 1}])",
            std::format(
                R"("skins": [{{"joints": [0]}}],
                   "animations": [{{"name": "{}", "channels": [{{"sampler": 0, "target": {{"node": 0,
                                   "path": "translation"}}}}], "samplers": [{{"input": 2, "output": 0}}]}}],)",
                ClipName
            )
        );
        const core::Result<cooker::GltfCookSummary> Cooked =
            cooker::CookGltfFile(Source, Out, {.GenerateLods = false, .LogicalPrefix = Prefix});
        REQUIRE(Cooked);
        REQUIRE(Cooked->Model.AnimationLogicalPaths.size() == 1u);
        return Cooked->Model.AnimationLogicalPaths.front();
    };
    const std::string OtherClip = Cook("engine://models/triangle/nested", "walk");
    const std::string OldClip = Cook("engine://models/triangle", "walk");
    const std::string NewClip = Cook("engine://models/triangle", "run");
    REQUIRE(OldClip != NewClip);

    const core::Result<std::vector<u8>> Bytes =
        platform::ReadFileBytes(Temporary.Path / "cooked" / "asset_manifest.json");
    REQUIRE(Bytes);
    const core::Json Manifest =
        test::ValueOf(core::Json::Parse({reinterpret_cast<const char*>(Bytes->data()), Bytes->size()}));
    const core::Json& Assets = Manifest["assets"];
    CHECK_FALSE(Assets.Contains(OldClip));
    CHECK(Assets.Contains(NewClip));
    CHECK(Assets.Contains(OtherClip));
    CHECK(Assets.Contains("engine://models/triangle"));
}

TEST_CASE("The glTF cooker says which texture placement it does not apply", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_uv_not_applied");
    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}])",
        R"("extensionsUsed": ["KHR_texture_transform"], "textures": [{"source": 0}],
           "images": [{"uri": "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="}],
           "materials": [{"name": "Tiled", "emissiveTexture": {"index": 0, "texCoord": 1},
                          "pbrMetallicRoughness": {"baseColorTexture": {"index": 0,
                              "extensions": {"KHR_texture_transform": {"scale": [2, 2]}}}},
                          "normalTexture": {"index": 0}}],)"
    );
    std::vector<std::string> Warnings;
    const u64 Sink = core::Logger::AddSink([&](const core::LogRecord& Record) {
        if (Record.Message.contains("UV set")) {
            Warnings.emplace_back(Record.Message);
        }
    });
    const bool Cooked = cooker::CookGltfFile(
                            (Temporary.Path / "triangle.gltf").string(),
                            (Temporary.Path / "cooked").string(),
                            {.GenerateLods = false}
    )
                            .has_value();
    core::Logger::RemoveSink(Sink);
    REQUIRE(Cooked);
    REQUIRE(Warnings.size() == 2u);
    CHECK(Warnings[0].contains("'Tiled': the base color"));
    CHECK(Warnings[1].contains("'Tiled': the emissive"));
}

TEST_CASE("A glTF cook fails when a texture its material names cannot be cooked", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_texture");
    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}])",
        R"("textures": [{"source": 0}], "images": [{"uri": "paint.png"}],
           "materials": [{"name": "Paint", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],)"
    );
    WriteFile(Temporary.Path / "paint.png", "not an image");
    const core::Result<cooker::GltfCookSummary> Cooked = cooker::CookGltfFile(
        (Temporary.Path / "triangle.gltf").string(),
        (Temporary.Path / "cooked").string(),
        {.GenerateLods = false}
    );
    CheckFails(Cooked, core::ErrorCode::InvalidData, "material 0 ('Paint'): albedo texture: image 'paint.png'");
}

TEST_CASE("A glTF cook fails when a texture its sidecar names is missing", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_sidecar_texture");
    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}])",
        R"("materials": [{"name": "Face"}],)"
    );
    WriteFile(
        Temporary.Path / "triangle.gltf.cook.json",
        R"({"materials": [{"match": "Face", "face_sdf": "face_sfd.png"}]})"
    );
    const core::Result<cooker::GltfCookSummary> Cooked = cooker::CookGltfFile(
        (Temporary.Path / "triangle.gltf").string(),
        (Temporary.Path / "cooked").string(),
        {.GenerateLods = false}
    );
    CheckFails(Cooked, core::ErrorCode::IoFailed, "sidecar texture 'face_sfd.png'");
}

TEST_CASE("A cook with --stamp names every file it read, so a build cooks again when one changes", "[cooker][cli]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_stamp");
    const std::filesystem::path Folder = Temporary.Path / "my models";
    std::filesystem::create_directories(Folder);
    const auto CookAndReadRule = [&](std::string_view File) {
        const std::string Input = (Folder / File).generic_string();
        const std::string Output = (Temporary.Path / "cooked").generic_string();
        const std::string Stamp = (Temporary.Path / "stamps" / "cook.stamp").generic_string();
        const std::array<std::string_view, 8> Args{
            "--input",
            Input,
            "--output",
            Output,
            "--prefix",
            "game://cooked_file",
            "--stamp",
            Stamp,
        };
        REQUIRE(cooker::RunCookerCli(Args) == 0);
        CHECK(std::filesystem::is_regular_file(Stamp));
        std::string Rule = platform::ReadFileText(Stamp + ".d").value_or("");
        CHECK(Rule.starts_with(Stamp + ":"));
        return Rule;
    };

    constexpr std::array<char, 21> OneRedTexel{0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 24, 0, 0, 0, '\x7f'};
    WriteFile(Folder / "paint #1.tga", std::string_view(OneRedTexel.data(), OneRedTexel.size()));
    WriteFile(Folder / "ramp.tga", std::string_view(OneRedTexel.data(), OneRedTexel.size()));
    WriteTriangleGltf(
        Folder,
        R"([{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}])",
        R"("textures": [{"source": 0}], "images": [{"uri": "paint%20%231.tga"}],
           "materials": [{"name": "Paint", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],)"
    );
    WriteFile(Folder / "triangle.gltf.cook.json", R"({"materials": [{"match": "Paint", "ramp": "ramp.tga"}]})");
    const std::string ModelRule = CookAndReadRule("triangle.gltf");
    for (const std::string_view File :
         {"triangle.gltf", "triangle.bin", "paint\\ \\#1.tga", "triangle.gltf.cook.json", "ramp.tga"}) {
        INFO(File);
        CHECK(ModelRule.contains(std::format("/my\\ models/{}", File)));
    }

    WriteFile(Folder / "base.material.json", R"({"roughness": 0.5})");
    WriteFile(Folder / "middle.material.json", R"({"parent": "base.material.json"})");
    WriteFile(Folder / "child.material.json", R"({"parent": "middle.material.json"})");
    const std::string MaterialRule = CookAndReadRule("child.material.json");
    CHECK(MaterialRule.contains("/my\\ models/middle.material.json"));
    CHECK(MaterialRule.contains("/my\\ models/base.material.json"));
}

TEST_CASE("A glTF cook names a bad sidecar or bad mesh and skips primitives it cannot use", "[cooker]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_gltf_data");
    const std::string Source = (Temporary.Path / "triangle.gltf").string();
    const std::string Out = (Temporary.Path / "cooked").string();
    const cooker::GltfCookOptions Options{.GenerateLods = false, .GenerateMipmaps = false};

    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1},
            {"attributes": {"POSITION": 0}, "indices": 1, "mode": 1},
            {"attributes": {"POSITION": 0}}])",
        R"("animations": [{"name": "Empty", "channels": [], "samplers": []}],)"
    );
    const core::Result<cooker::GltfCookSummary> Cooked = cooker::CookGltfFile(Source, Out, Options);
    REQUIRE(Cooked);
    CHECK(Cooked->MeshesCooked == 1u);
    CHECK(Cooked->MaterialsCooked == 1u);
    CHECK(Cooked->AnimationsCooked == 0u);

    WriteTriangleGltf(Temporary.Path, R"([{"attributes": {"POSITION": 0}, "indices": 0}])");
    WriteFile(Temporary.Path / "triangle.gltf.cook.json", "{}");
    const core::Result<cooker::GltfCookSummary> NothingToDraw = cooker::CookGltfFile(Source, Out, Options);
    REQUIRE(NothingToDraw);
    CHECK(NothingToDraw->MeshesCooked == 0u);

    WriteTriangleGltf(Temporary.Path);
    WriteFile(Temporary.Path / "triangle.gltf.cook.json", "{ not json");
    CheckFails(cooker::CookGltfFile(Source, Out, Options), core::ErrorCode::InvalidData, "Invalid cook sidecar");
    std::filesystem::remove(Temporary.Path / "triangle.gltf.cook.json");

    WriteTriangleGltf(Temporary.Path, R"([{"attributes": {"POSITION": 0}, "indices": 1}])", "", 7u);
    CheckFails(cooker::CookGltfFile(Source, Out, Options), core::ErrorCode::InvalidData, "out of vertex bounds");
}

TEST_CASE("A mesh without UVs still gets unit tangents along its surface", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_no_uv_tangents");
    WriteTriangleGltf(Temporary.Path);
    REQUIRE(
        cooker::CookGltfFile(
            (Temporary.Path / "triangle.gltf").string(),
            (Temporary.Path / "cooked").string(),
            cooker::GltfCookOptions{
                .GenerateLods = false,
                .GenerateMipmaps = false,
                .LogicalPrefix = "engine://models/triangle"
            }
        )
    );
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.string()});
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const asset::MeshLease Lease = Assets.LoadMeshSync("engine://models/triangle/mesh_0");
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get());
    REQUIRE(Mesh != nullptr);
    REQUIRE(Mesh->Vertices.size() == 3u);
    for (const asset::PbrStaticVertex& Vertex : Mesh->Vertices) {
        CHECK(Vertex.Normal == std::array<f32, 3>{0.0f, 0.0f, -1.0f});
        CHECK(Vertex.Tangent == std::array<f32, 4>{-1.0f, 0.0f, 0.0f, 1.0f});
    }
    Assets.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("Clips that share a name each keep their own cooked file", "[cooker][anim]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_same_clip_names");
    constexpr std::string_view Move =
        R"("channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}],
           "samplers": [{"input": 2, "output": 0}])";
    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1}])",
        std::format(
            R"("skins": [{{"joints": [0]}}],
               "animations": [{{"name": "walk", {0}}}, {{"name": "walk", {0}}}, {{"name": "walk_1", {0}}}],)",
            Move
        )
    );
    const core::Result<cooker::GltfCookSummary> Cooked = cooker::CookGltfFile(
        (Temporary.Path / "triangle.gltf").string(),
        (Temporary.Path / "cooked").string(),
        cooker::GltfCookOptions{.GenerateLods = false, .GenerateMipmaps = false}
    );
    REQUIRE(Cooked);
    REQUIRE(Cooked->AnimationsCooked == 3u);
    const std::vector<std::string>& Paths = Cooked->Model.AnimationLogicalPaths;
    CHECK(std::set<std::string>(Paths.begin(), Paths.end()).size() == 3u);
}

TEST_CASE("The glTF cooker names the animated nodes that no skin holds", "[cooker][anim]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_unplayed_nodes");
    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1}])",
        R"("animations": [{"name": "open", "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}],
                           "samplers": [{"input": 2, "output": 0}]}],)"
    );
    std::vector<std::string> Warnings;
    const u64 Sink = core::Logger::AddSink([&](const core::LogRecord& Record) {
        if (Record.Level == core::LogLevel::Warn) {
            Warnings.emplace_back(Record.Message);
        }
    });
    const core::Result<cooker::GltfCookSummary> Cooked = cooker::CookGltfFile(
        (Temporary.Path / "triangle.gltf").string(),
        (Temporary.Path / "cooked").string(),
        {.GenerateLods = false}
    );
    core::Logger::RemoveSink(Sink);
    REQUIRE(Cooked);
    CHECK(Cooked->AnimationsCooked == 0u);
    REQUIRE(Warnings.size() == 1u);
    CHECK(Warnings.front().contains("anim_open' does not move 'Tri'"));
}

TEST_CASE("A glTF cooks when two skins bind a joint in different poses", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooker_two_bind_poses");
    const auto CookWithSecondBindHeight = [&](f32 HeightM) {
        std::array<f32, 32> Matrices{};
        for (usize Diagonal = 0; Diagonal < 4u; ++Diagonal) {
            Matrices[Diagonal * 5u] = 1.0f;
            Matrices[16u + (Diagonal * 5u)] = 1.0f;
        }
        Matrices[16u + 13u] = HeightM;
        {
            std::ofstream Out(Temporary.Path / "skins.bin", std::ios::binary);
            Out.write(reinterpret_cast<const char*>(Matrices.data()), sizeof(Matrices));
        }
        WriteFile(
            Temporary.Path / "skins.gltf",
            R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": "Hips"}],
                "skins": [{"name": "Body", "joints": [0], "inverseBindMatrices": 0},
                          {"name": "Outfit", "joints": [0], "inverseBindMatrices": 1}],
                "buffers": [{"uri": "skins.bin", "byteLength": 128}],
                "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 64},
                                {"buffer": 0, "byteOffset": 64, "byteLength": 64}],
                "accessors": [{"bufferView": 0, "componentType": 5126, "count": 1, "type": "MAT4"},
                              {"bufferView": 1, "componentType": 5126, "count": 1, "type": "MAT4"}]})"
        );
        return cooker::CookGltfFile(
            (Temporary.Path / "skins.gltf").string(),
            (Temporary.Path / "cooked").string(),
            {.GenerateLods = false}
        );
    };
    CHECK(CookWithSecondBindHeight(0.0f));
    CHECK(CookWithSecondBindHeight(0.5f));
}

TEST_CASE("Mesh, skeleton and animation cooking refuse empty data", "[cooker]") {
    CheckFails(cooker::CookMeshData({}, core::Uuid{}), core::ErrorCode::InvalidData, "empty vertices");
    cooker::RawMeshCookInput OutOfRange{};
    OutOfRange.Vertices.resize(3);
    OutOfRange.Indices = {0u, 1u, 7u};
    OutOfRange.Submeshes = {{.FirstIndex = 0, .IndexCount = 3, .MaterialSlot = 0}};
    OutOfRange.MaterialSlotPaths = {"engine://models/x/mat_0"};
    CheckFails(cooker::CookMeshData(OutOfRange, core::Uuid{}), core::ErrorCode::InvalidData, "out of vertex bounds");
    cooker::RawMeshCookInput TooShort{};
    TooShort.Vertices.resize(3);
    TooShort.Indices = {0u, 1u, 2u};
    TooShort.Submeshes = {{.FirstIndex = 0, .IndexCount = 2, .MaterialSlot = 0}};
    CheckFails(cooker::CookMeshData(TooShort, core::Uuid{}), core::ErrorCode::InvalidData, "No valid submeshes");
    CheckFails(cooker::CookSkeletonData({}, core::Uuid{}), core::ErrorCode::InvalidData, "Skeleton must have");
    CheckFails(cooker::CookAnimationData({}, core::Uuid{}), core::ErrorCode::InvalidData, "empty channels");
    REQUIRE(cooker::CookMaterialData({}, core::Uuid{}));
}

TEST_CASE("glTF and VMD cooking name a missing or unreadable input", "[cooker]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_files");
    const std::string Out = (Temporary.Path / "cooked").string();
    CheckFails(
        cooker::CookGltfFile((Temporary.Path / "missing.gltf").string(), Out),
        core::ErrorCode::NotFound,
        "does not exist"
    );
    CheckFails(
        cooker::CookGltfFile((Temporary.Path / "missing.gltf").string(), Out, {.LogicalPrefix = "models/x"}),
        core::ErrorCode::InvalidData,
        "content root"
    );
    WriteFile(Temporary.Path / "broken.gltf", "{ not json");
    CheckFails(
        cooker::CookGltfFile((Temporary.Path / "broken.gltf").string(), Out),
        core::ErrorCode::InvalidData,
        "loadGltf failed"
    );

    const std::string Vmd = (Temporary.Path / "dance.vmd").string();
    const std::string Model = (Temporary.Path / "model.gltf").string();
    CheckFails(cooker::CookVmdFile(Vmd, Model, Out), core::ErrorCode::IoFailed, "cannot open motion");
    WriteFile(Temporary.Path / "dance.vmd", "Vocaloid Motion Data 0002");
    CheckFails(cooker::CookVmdFile(Vmd, Model, Out), core::ErrorCode::IoFailed, "cannot open model");
    CheckFails(
        cooker::CookVmdFile(Vmd, Model, Out, {.ModelPrefix = "models/m"}),
        core::ErrorCode::InvalidData,
        "content root"
    );
    WriteFile(Temporary.Path / "model.gltf", "{}");
    const core::Result<cooker::VmdCookSummary> Short = cooker::CookVmdFile(Vmd, Model, Out);
    REQUIRE_FALSE(Short);
    CHECK(Short.error().Code == core::ErrorCode::InvalidData);
    CHECK(Short.error().Message.find("dance.vmd: not a VMD file") != std::string::npos);
}

TEST_CASE("A glTF cook refuses an accessor that reaches past its data", "[cooker]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_gltf_accessor");
    const std::string Source = (Temporary.Path / "triangle.gltf").string();
    const std::string Out = (Temporary.Path / "cooked").string();
    const auto CheckRefused = [&](std::string_view Right, std::string_view Wrong, std::string_view Reason) {
        WriteTriangleGltf(Temporary.Path);
        const core::Result<std::string> Text = platform::ReadFileText(Source);
        REQUIRE(Text);
        std::string Damaged = *Text;
        const usize At = Damaged.find(Right);
        REQUIRE(At != std::string::npos);
        WriteFile(Source, Damaged.replace(At, Right.size(), Wrong));
        INFO(Wrong);
        CheckFails(
            cooker::CookGltfFile(Source, Out, {.GenerateLods = false, .GenerateMipmaps = false}),
            core::ErrorCode::InvalidData,
            Reason
        );
    };
    CheckRefused(R"("bufferView": 0)", R"("bufferView": 9)", "buffer view 9 does not exist");
    CheckRefused(R"("buffer": 0)", R"("buffer": 3)", "buffer view 0 does not exist");
    CheckRefused(R"("byteLength": 36)", R"("byteLength": 3600)", "past the end of its buffer");
    CheckRefused(R"("byteLength": 36)", R"("byteLength": 35)", "accessor 0");
    CheckRefused(R"("count": 3)", R"("count": 4)", "accessor 0");
    CheckRefused(R"("count": 3)", R"("count": 4611686018427387904)", "accessor 0");
    CheckRefused(R"("bufferView": 0, )", R"("bufferView": 0, "byteOffset": 100000, )", "accessor 0");
    CheckRefused(
        R"("bufferView": 0, )",
        R"("sparse": {"count": 9, "indices": {"bufferView": 1, "componentType": 5123},
                      "values": {"bufferView": 0}}, )",
        "accessor 0"
    );
}

TEST_CASE("A glTF cook refuses a triangle or a material that names what is not there", "[cooker]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_gltf_index");
    const std::string Source = (Temporary.Path / "triangle.gltf").string();
    const std::string Out = (Temporary.Path / "cooked").string();
    const cooker::GltfCookOptions Options{.GenerateLods = false, .GenerateMipmaps = false};
    constexpr std::string_view Glowing = R"("materials": [{"emissiveFactor": [1, 1, 1]}],)";

    WriteTriangleGltf(
        Temporary.Path,
        R"([{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}])",
        Glowing,
        60000u
    );
    CheckFails(cooker::CookGltfFile(Source, Out, Options), core::ErrorCode::InvalidData, "out of vertex bounds");

    WriteTriangleGltf(Temporary.Path, R"([{"attributes": {"POSITION": 0}, "indices": 1, "material": 7}])", Glowing);
    CheckFails(cooker::CookGltfFile(Source, Out, Options), core::ErrorCode::InvalidData, "material 7");
}

TEST_CASE("VMD baking names what is wrong with the motion bytes", "[cooker][anim]") {
    using namespace std::string_view_literals;
    const auto Bake = [](std::string_view Bytes) {
        return cooker::BakeVmdMotion(
            std::span(reinterpret_cast<const u8*>(Bytes.data()), Bytes.size()),
            R"({"extras": {"mmd": {"bones": []}}})"
        );
    };
    CheckFails(Bake("short"), core::ErrorCode::InvalidData, "too short");
    CheckFails(Bake(std::string(30, 'x')), core::ErrorCode::InvalidData, "bad signature");
    CheckFails(Bake("Vocaloid Motion Data 0002\0\0\0\0\0"sv), core::ErrorCode::InvalidData, "truncated VMD header");
    std::string Header("Vocaloid Motion Data 0002", 25);
    Header.resize(50, '\0');
    CheckFails(Bake(Header + "\x01\x02"), core::ErrorCode::InvalidData, "truncated section count");
    CheckFails(Bake(Header + std::string("\x05\x00\x00\x00", 4)), core::ErrorCode::InvalidData, "larger than the file");
    CheckFails(cooker::BakeVmdMotion({}, "not json"), core::ErrorCode::InvalidData, "too short");
}
#endif
