#pragma once

#include <concepts>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/BinaryCodec.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::core {

class JsonObjectReader;

enum class AssetPathKind : u8 {
    Mesh,
    Material,
    Texture,
    LightProfile,
    ColorLut,
    AnimationClip,
    Sound,
    SoundCue,
    Skeleton,
    Avatar,
    ParticleEffect,
    AnimationGraph,
    Prefab,
    Scene,
    Behavior,
    UiScreen,
    Sequence,
    WaterFlow,
    SeaShore,
    Terrain,
};

// A path written out in the source: the compiler refuses text made at run time.
class PathLiteral {
public:
    template <std::convertible_to<std::string_view> TextType>
    // NOLINTNEXTLINE(google-explicit-constructor): stands in for the literal in AssetPath("engine://...")
    consteval PathLiteral(const TextType& InText)
        : Text(InText) {}

    [[nodiscard]] constexpr std::string_view GetText() const noexcept {
        return Text;
    }

private:
    std::string_view Text;
};

struct PathText;

// Game code names an engine asset only with a literal, so that packaging finds every one of them in the source
// (plana_cooker --package). A name put together at run time is InGame: packages hold all of the game's own content.
template <AssetPathKind Kind>
class AssetPath {
public:
    AssetPath() = default;
    explicit AssetPath(PathLiteral InPath)
        : Path(InPath.GetText()) {}
    // For paths read from data and tools; plana/core/PathText.h, which game code may not include.
    explicit AssetPath(const PathText& InPath);

    // PathInGame is relative to the game's content folder: InGame("ui/cards/" + Name) is "game://ui/cards/<Name>".
    [[nodiscard]] static AssetPath InGame(std::string_view PathInGame) {
        AssetPath Made;
        Made.Path = "game://" + std::string(PathInGame);
        return Made;
    }

    [[nodiscard]] const std::string& GetPath() const noexcept {
        return Path;
    }
    [[nodiscard]] bool IsSet() const noexcept {
        return !Path.empty();
    }

    bool operator==(const AssetPath&) const = default;

private:
    friend struct FieldCodec<AssetPath>;
    friend class JsonObjectReader;

    [[nodiscard]] static AssetPath FromData(std::string_view Text) {
        AssetPath Read;
        Read.Path = Text;
        return Read;
    }

    std::string Path;
};

using MeshPath = AssetPath<AssetPathKind::Mesh>;
using MaterialPath = AssetPath<AssetPathKind::Material>;
using TexturePath = AssetPath<AssetPathKind::Texture>;
using LightProfilePath = AssetPath<AssetPathKind::LightProfile>;
using ColorLutPath = AssetPath<AssetPathKind::ColorLut>;
using AnimationClipPath = AssetPath<AssetPathKind::AnimationClip>;
using SoundPath = AssetPath<AssetPathKind::Sound>;
using SoundCuePath = AssetPath<AssetPathKind::SoundCue>;
using SkeletonPath = AssetPath<AssetPathKind::Skeleton>;
using AvatarPath = AssetPath<AssetPathKind::Avatar>;
using ParticleEffectPath = AssetPath<AssetPathKind::ParticleEffect>;
using AnimationGraphPath = AssetPath<AssetPathKind::AnimationGraph>;
using PrefabPath = AssetPath<AssetPathKind::Prefab>;
using ScenePath = AssetPath<AssetPathKind::Scene>;
using BehaviorPath = AssetPath<AssetPathKind::Behavior>;
using UiScreenPath = AssetPath<AssetPathKind::UiScreen>;
using SequencePath = AssetPath<AssetPathKind::Sequence>;
using WaterFlowPath = AssetPath<AssetPathKind::WaterFlow>;
using SeaShorePath = AssetPath<AssetPathKind::SeaShore>;
using TerrainPath = AssetPath<AssetPathKind::Terrain>;

inline constexpr std::string_view PrefabFileSuffix = ".prefab.json";
inline constexpr std::string_view AnimationGraphFileSuffix = ".animgraph.json";
inline constexpr std::string_view SoundCueFileSuffix = ".soundcue.json";
inline constexpr std::string_view BehaviorFileSuffix = ".behavior.json";
inline constexpr std::string_view UiScreenFileSuffix = ".ui.json";
// The Editor's own content; a packaged game does not have it.
inline constexpr std::string_view EditorContentPrefix = "engine://editor/";
inline constexpr std::string_view EditorUiPathPrefix = "engine://editor/ui/";
inline constexpr std::string_view ParticleEffectFileSuffix = ".particle.json";
inline constexpr std::string_view SequenceFileSuffix = ".sequence.json";
inline constexpr std::string_view WaterFlowFileSuffix = ".water.json";
inline constexpr std::string_view SeaShoreFileSuffix = ".shore.json";
inline constexpr std::string_view TerrainFileSuffix = ".terrain.json";
// The images beside a .terrain.json that hold its heights and its layer weights.
inline constexpr std::string_view TerrainHeightsSuffix = ".terrain.heights.png";
inline constexpr std::string_view TerrainLayersSuffix = ".terrain.layers.png";
inline constexpr std::string_view PlaytestFileSuffix = ".playtest.json";

[[nodiscard]] constexpr bool IsEditorUiPath(std::string_view Path) noexcept {
    return Path.starts_with(EditorUiPathPrefix) || Path.starts_with("game://editor/ui/");
}

[[nodiscard]] std::string_view DescribeAssetPathKind(AssetPathKind Kind);

[[nodiscard]] Result<void> CheckAssetPathForm(AssetPathKind Kind, std::string_view Path);

template <AssetPathKind PathKind>
struct FieldCodec<AssetPath<PathKind>> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const AssetPath<PathKind>& Value) {
        return Value.GetPath();
    }

    [[nodiscard]] static Result<AssetPath<PathKind>> FromJson(const Json& Value) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            return Fail(
                ErrorCode::InvalidData,
                "expected " + std::string(DescribeAssetPathKind(PathKind)) + " path string"
            );
        }
        if (!Text->empty()) {
            if (Result<void> Checked = CheckAssetPathForm(PathKind, *Text); !Checked) {
                return Fail(std::move(Checked).error());
            }
        }
        return AssetPath<PathKind>::FromData(*Text);
    }
};

template <AssetPathKind PathKind>
struct BinaryCodec<AssetPath<PathKind>> {
    static void Write(BitWriter& Writer, const AssetPath<PathKind>& Value, f64 = 0.0) {
        Writer.WriteText(Value.GetPath());
    }
    [[nodiscard]] static bool Read(BitReader& Reader, AssetPath<PathKind>& OutValue, f64 = 0.0) {
        Result<AssetPath<PathKind>> Path =
            FieldCodec<AssetPath<PathKind>>::FromJson(Json(Reader.ReadText(MaxBinaryTextLength)));
        if (Reader.HasFailed() || !Path) {
            return false;
        }
        OutValue = *std::move(Path);
        return true;
    }
};

}  // namespace plana::core
