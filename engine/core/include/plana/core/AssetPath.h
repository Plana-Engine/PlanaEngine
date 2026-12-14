#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::core {

// What a content path names. Each kind has its own path type below, so a texture path cannot go where a mesh path
// belongs (a compile error) and every path read from data is checked for its form when it is read.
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
};

// A content path: it names its content root (`engine://...` or `game://...`, AssetManager's asset keys and the VFS),
// or is empty for "none". The constructor takes the text as written; FieldCodec refuses data whose text has not the
// form of its kind (CheckAssetPathForm), so scene, prefab and agent edits never store a path that cannot load.
template <AssetPathKind Kind>
class AssetPath {
public:
    AssetPath() = default;
    explicit AssetPath(std::string_view InPath)
        : Path(InPath) {}

    [[nodiscard]] const std::string& GetPath() const noexcept {
        return Path;
    }
    [[nodiscard]] bool IsSet() const noexcept {
        return !Path.empty();
    }

    bool operator==(const AssetPath&) const = default;

private:
    std::string Path;
};

using MeshPath = AssetPath<AssetPathKind::Mesh>;
using MaterialPath = AssetPath<AssetPathKind::Material>;
using TexturePath = AssetPath<AssetPathKind::Texture>;
// An IES light profile (`.ies`).
using LightProfilePath = AssetPath<AssetPathKind::LightProfile>;
// A color grading lookup table (`.cube`).
using ColorLutPath = AssetPath<AssetPathKind::ColorLut>;
using AnimationClipPath = AssetPath<AssetPathKind::AnimationClip>;
using SoundPath = AssetPath<AssetPathKind::Sound>;
// A `.soundcue.json` (audio::SoundCueDescription): what world::SoundPlayRequest plays.
using SoundCuePath = AssetPath<AssetPathKind::SoundCue>;
using SkeletonPath = AssetPath<AssetPathKind::Skeleton>;
using AvatarPath = AssetPath<AssetPathKind::Avatar>;
using ParticleEffectPath = AssetPath<AssetPathKind::ParticleEffect>;
// An `.animgraph.json` (anim::AnimationGraph).
using AnimationGraphPath = AssetPath<AssetPathKind::AnimationGraph>;
// A `.prefab.json` in engine://prefabs/, game://prefabs/ or engine://local/prefabs/ (subfolders allowed). Game C++
// code names prefabs through the generated `plana/games/<game>/Prefabs.h` (cmake/PlanaGameProject.cmake), so a wrong
// name fails to compile.
using PrefabPath = AssetPath<AssetPathKind::Prefab>;
using ScenePath = AssetPath<AssetPathKind::Scene>;
// A `.behavior.json` (ai::BehaviorDescription): an NPC's state machine.
using BehaviorPath = AssetPath<AssetPathKind::Behavior>;
// A UI screen file (`.ui.json`, plana::ui).
using UiScreenPath = AssetPath<AssetPathKind::UiScreen>;

inline constexpr std::string_view PrefabFileSuffix = ".prefab.json";
inline constexpr std::string_view AnimationGraphFileSuffix = ".animgraph.json";
inline constexpr std::string_view SoundCueFileSuffix = ".soundcue.json";
inline constexpr std::string_view BehaviorFileSuffix = ".behavior.json";
inline constexpr std::string_view UiScreenFileSuffix = ".ui.json";

// What a Kind path names, in words for messages ("a prefab", "an animation clip").
[[nodiscard]] std::string_view DescribeAssetPathKind(AssetPathKind Kind);

// Empty when Path (not empty) has the form of a Kind path, otherwise what is wrong with it.
[[nodiscard]] std::string CheckAssetPathForm(AssetPathKind Kind, std::string_view Path);

// Reflected as the path string; an empty string is "none", any other text without the form of its kind is refused.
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
            if (std::string FormError = CheckAssetPathForm(PathKind, *Text); !FormError.empty()) {
                return Fail(ErrorCode::InvalidData, std::move(FormError));
            }
        }
        return AssetPath<PathKind>(*Text);
    }
};

}  // namespace plana::core
