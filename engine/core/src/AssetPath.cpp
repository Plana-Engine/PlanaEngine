#include "plana/core/AssetPath.h"

#include <format>
#include <initializer_list>
#include <optional>

namespace plana::core {

std::string_view DescribeAssetPathKind(AssetPathKind Kind) {
    switch (Kind) {
        case AssetPathKind::Mesh:
            return "a mesh";
        case AssetPathKind::Material:
            return "a material";
        case AssetPathKind::Texture:
            return "a texture";
        case AssetPathKind::LightProfile:
            return "a light profile";
        case AssetPathKind::ColorLut:
            return "a color lookup table";
        case AssetPathKind::AnimationClip:
            return "an animation clip";
        case AssetPathKind::Sound:
            return "a sound";
        case AssetPathKind::SoundCue:
            return "a sound cue";
        case AssetPathKind::Skeleton:
            return "a skeleton";
        case AssetPathKind::Avatar:
            return "an avatar";
        case AssetPathKind::ParticleEffect:
            return "a particle effect";
        case AssetPathKind::AnimationGraph:
            return "an animation graph";
        case AssetPathKind::Prefab:
            return "a prefab";
        case AssetPathKind::Scene:
            return "a scene";
        case AssetPathKind::Behavior:
            return "a behavior";
        case AssetPathKind::UiScreen:
            return "a UI screen";
        case AssetPathKind::Sequence:
            return "a sequence";
        case AssetPathKind::WaterFlow:
            return "a water flow";
        case AssetPathKind::SeaShore:
            return "a sea shore";
        case AssetPathKind::Terrain:
            return "a terrain";
    }
    return "a content";
}

namespace {

// Empty for a kind whose files can have any extension.
[[nodiscard]] std::string_view RequiredFileSuffix(AssetPathKind Kind) {
    switch (Kind) {
        case AssetPathKind::SoundCue:
            return SoundCueFileSuffix;
        case AssetPathKind::AnimationGraph:
            return AnimationGraphFileSuffix;
        case AssetPathKind::Prefab:
            return PrefabFileSuffix;
        case AssetPathKind::Behavior:
            return BehaviorFileSuffix;
        case AssetPathKind::UiScreen:
            return UiScreenFileSuffix;
        case AssetPathKind::Sequence:
            return SequenceFileSuffix;
        case AssetPathKind::Mesh:
        case AssetPathKind::Material:
        case AssetPathKind::Texture:
        case AssetPathKind::LightProfile:
        case AssetPathKind::ColorLut:
        case AssetPathKind::AnimationClip:
        case AssetPathKind::Sound:
        case AssetPathKind::Skeleton:
        case AssetPathKind::Avatar:
        case AssetPathKind::ParticleEffect:
        case AssetPathKind::Scene:
        case AssetPathKind::WaterFlow:
        case AssetPathKind::SeaShore:
        case AssetPathKind::Terrain:
            return {};
    }
    return {};
}

// The path without the first of these prefixes it starts with; nothing when it starts with none or ends there.
[[nodiscard]] std::optional<std::string_view> TextAfterAnyPrefix(
    std::string_view Path,
    std::initializer_list<std::string_view> Prefixes
) {
    for (const std::string_view Prefix : Prefixes) {
        if (Path.starts_with(Prefix) && Path.size() > Prefix.size()) {
            return Path.substr(Prefix.size());
        }
    }
    return std::nullopt;
}

}  // namespace

Result<void> CheckAssetPathForm(AssetPathKind Kind, std::string_view Path) {
    const auto Refuse = [Kind, Path](std::string_view Reason) {
        return Fail(
            ErrorCode::InvalidData,
            std::format("'{}' is not {} path: {}", Path, DescribeAssetPathKind(Kind), Reason)
        );
    };
    if (Path.contains('\\')) {
        return Refuse("use forward slashes");
    }
    if (!TextAfterAnyPrefix(Path, {"engine://", "game://"})) {
        return Refuse(
            "it does not name its content root; write it as 'engine://...' or 'game://...' "
            "(python scripts/content/migrate_scenes.py converts old scenes)"
        );
    }
    const std::string_view Suffix = RequiredFileSuffix(Kind);
    if (!Path.ends_with(Suffix)) {
        return Refuse(std::format("its file name must end in {}", Suffix));
    }
    if (Kind == AssetPathKind::Prefab) {
        const std::optional<std::string_view> File = TextAfterAnyPrefix(
            Path,
            {"engine://prefabs/", "game://prefabs/", "engine://local/prefabs/", "engine://editor/prefabs/"}
        );
        if (!File || File->size() <= Suffix.size()) {
            return Refuse(
                "prefabs live in engine://prefabs/, game://prefabs/ or engine://local/prefabs/ "
                "(the Editor's own in engine://editor/prefabs/)"
            );
        }
    }
    if (Kind == AssetPathKind::UiScreen && IsEditorUiPath(Path)) {
        return Refuse("engine://editor/ui/... holds Editor UI screens, not runtime ones");
    }
    return {};
}

}  // namespace plana::core
