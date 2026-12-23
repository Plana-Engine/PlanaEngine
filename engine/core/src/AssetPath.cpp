#include "plana/core/AssetPath.h"

#include <algorithm>
#include <array>
#include <format>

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
    }
    return "a content";
}

Result<void> CheckAssetPathForm(AssetPathKind Kind, std::string_view Path) {
    if (Kind == AssetPathKind::Prefab) {
        constexpr std::array<std::string_view, 3> Folders = {
            "engine://prefabs/",
            "game://prefabs/",
            "engine://local/prefabs/"
        };
        const auto Folder = std::ranges::find_if(Folders, [Path](std::string_view Prefix) {
            return Path.starts_with(Prefix);
        });
        if (Folder == Folders.end() || !Path.ends_with(PrefabFileSuffix) ||
            Path.size() <= Folder->size() + PrefabFileSuffix.size() || Path.find('\\') != std::string_view::npos) {
            return Fail(
                ErrorCode::InvalidData,
                std::format(
                    "'{}' is not a prefab path: prefabs live in engine://prefabs/, game://prefabs/ or "
                    "engine://local/prefabs/, end in {} and use forward slashes",
                    Path,
                    PrefabFileSuffix
                )
            );
        }
        return {};
    }
    const bool HasRoot =
        (Path.starts_with("engine://") && Path.size() > 9u) || (Path.starts_with("game://") && Path.size() > 7u);
    if (!HasRoot || Path.find('\\') != std::string_view::npos) {
        return Fail(
            ErrorCode::InvalidData,
            std::format(
                "'{}' is not {} path: it does not name its content root; write it as 'engine://...' or 'game://...' "
                "with "
                "forward slashes "
                "(python scripts/content/migrate_scenes.py converts old scenes)",
                Path,
                DescribeAssetPathKind(Kind)
            )
        );
    }
    if (Kind == AssetPathKind::AnimationGraph && !Path.ends_with(AnimationGraphFileSuffix)) {
        return Fail(
            ErrorCode::InvalidData,
            std::format("'{}' is not an animation graph path: graphs end in {}", Path, AnimationGraphFileSuffix)
        );
    }
    if (Kind == AssetPathKind::SoundCue && !Path.ends_with(SoundCueFileSuffix)) {
        return Fail(
            ErrorCode::InvalidData,
            std::format("'{}' is not a sound cue path: sound cues end in {}", Path, SoundCueFileSuffix)
        );
    }
    if (Kind == AssetPathKind::Behavior && !Path.ends_with(BehaviorFileSuffix)) {
        return Fail(
            ErrorCode::InvalidData,
            std::format("'{}' is not a behavior path: behaviors end in {}", Path, BehaviorFileSuffix)
        );
    }
    if (Kind == AssetPathKind::UiScreen) {
        if (!Path.ends_with(UiScreenFileSuffix)) {
            return Fail(
                ErrorCode::InvalidData,
                std::format("'{}' is not a UI screen path: screens end in {}", Path, UiScreenFileSuffix)
            );
        }
        if (IsEditorUiPath(Path)) {
            return Fail(
                ErrorCode::InvalidData,
                std::format(
                    "'{}' is an Editor UI screen path (engine://ui/editor/...), not a runtime UI screen path",
                    Path
                )
            );
        }
    }
    if (Kind == AssetPathKind::Sequence && !Path.ends_with(SequenceFileSuffix)) {
        return Fail(
            ErrorCode::InvalidData,
            std::format("'{}' is not a sequence path: sequences end in {}", Path, SequenceFileSuffix)
        );
    }
    return {};
}

}  // namespace plana::core
