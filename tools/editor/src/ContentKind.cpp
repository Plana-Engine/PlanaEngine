#include "ContentKind.h"

#include <algorithm>
#include <array>
#include <string>

#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/editor/SceneHandoff.h"

namespace plana::editor {

namespace {

constexpr ContentKind Prefab{
    .Suffix = core::PrefabFileSuffix,
    .Label = "editor.asset.prefab",
    .Style = "editor_asset_prefab",
    .Icon = "editor.icon.entity",
    .Opens = true,
    .Places = true,
    .HasPicture = true,
};
constexpr ContentKind Particles{
    .Suffix = core::ParticleEffectFileSuffix,
    .Label = "editor.asset.particle",
    .Style = "editor_asset_particle",
    .Icon = "editor.icon.entity_particles",
    .Opens = true,
    .Places = true,
    .HasPicture = true,
};
constexpr ContentKind Scene{
    .Suffix = SceneFileSuffix,
    .Label = "editor.asset.scene",
    .Style = "editor_asset_scene",
    .Icon = "editor.icon.entity_environment",
    .Opens = true,
};

[[nodiscard]] constexpr ContentKind Model(std::string_view Suffix) {
    return {
        .Suffix = Suffix,
        .Label = "editor.asset.model",
        .Style = "editor_asset_model",
        .Icon = "editor.icon.entity_mesh",
        .Places = true,
    };
}
[[nodiscard]] constexpr ContentKind Image(std::string_view Suffix) {
    return {
        .Suffix = Suffix,
        .Label = "editor.asset.image",
        .Style = "editor_asset_image",
        .Icon = "editor.icon.plane",
    };
}
[[nodiscard]] constexpr ContentKind Sound(std::string_view Suffix) {
    return {
        .Suffix = Suffix,
        .Label = "editor.asset.sound",
        .Style = "editor_asset_sound",
        .Icon = "editor.icon.entity_sound",
    };
}
[[nodiscard]] constexpr ContentKind Video(std::string_view Suffix) {
    return {
        .Suffix = Suffix,
        .Label = "editor.asset.video",
        .Style = "editor_asset_image",
        .Icon = "editor.icon.play",
    };
}

constexpr std::array Kinds = {
    Prefab,
    Particles,
    Scene,
    ContentKind{
        .Suffix = ".material.json",
        .Label = "editor.asset.material",
        .Style = "editor_asset_material",
        .Icon = "editor.icon.sphere",
    },
    Sound(core::SoundCueFileSuffix),
    Model(".glb"),
    Model(".gltf"),
    Model(".vrm"),
    Model(".fbx"),
    Image(".png"),
    Image(".jpg"),
    Image(".jpeg"),
    Image(".tga"),
    Image(".hdr"),
    Sound(".wav"),
    Sound(".mp3"),
    Sound(".flac"),
    Video(".mp4"),
    Video(".mov"),
    Video(".webm"),
    Video(".mkv"),
};

}  // namespace

const ContentKind* FindContentKind(std::string_view Path) {
    const std::string Lower = core::ToLowerAscii(Path);
    const auto Found = std::ranges::find_if(Kinds, [&Lower](const ContentKind& Kind) {
        return Lower.ends_with(Kind.Suffix);
    });
    return Found != Kinds.end() ? &*Found : nullptr;
}

}  // namespace plana::editor
