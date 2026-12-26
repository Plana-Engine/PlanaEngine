#include "FilePathText.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <system_error>

#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"

namespace plana::editor {

std::optional<std::string> CompleteFilePath(std::string_view Typed, const FilePathDefaults& Defaults) {
    static constexpr std::array Suffixes = {SceneFileSuffix, core::PrefabFileSuffix, core::ParticleEffectFileSuffix};
    std::string Path(core::TrimAscii(Typed));
    std::ranges::replace(Path, '\\', '/');
    if (Path.empty() || Path.ends_with('/')) {
        return std::nullopt;
    }
    const bool Whole = std::ranges::any_of(Suffixes, [&Path](std::string_view Suffix) {
        return Path.ends_with(Suffix);
    });
    if (!Whole) {
        for (const std::string_view Part :
             {std::string_view(".json"), Defaults.Suffix.substr(0, Defaults.Suffix.find('.', 1))}) {
            if (Path.ends_with(Part)) {
                Path.resize(Path.size() - Part.size());
            }
        }
        Path += Defaults.Suffix;
    }
    const std::string_view Name = std::string_view(Path).substr(Path.find_last_of('/') + 1u);
    if (Name.starts_with('.')) {
        return std::nullopt;
    }
    const bool HasPlace = Path.contains(':') || Path.starts_with('/');
    const bool InFolder = Path.starts_with(std::format("{}/", Defaults.Folder));
    if (HasPlace) {
        return Path;
    }
    return InFolder ? std::format("{}://{}", Defaults.Mount, Path)
                    : std::format("{}://{}/{}", Defaults.Mount, Defaults.Folder, Path);
}

std::string FindContentPath(const platform::VirtualFileSystem& Vfs, std::string_view Path) {
    std::string_view Typed = core::TrimAscii(Path);
    // A file manager copies a path in quotes.
    if (Typed.size() > 1u && Typed.starts_with('"') && Typed.ends_with('"')) {
        Typed = Typed.substr(1u, Typed.size() - 2u);
    }
    const std::filesystem::path Absolute = platform::Utf8ToPath(Typed);
    if (!Absolute.is_absolute()) {
        return std::string(Typed);
    }
    // One folder can have several names: a link, or a short 8.3 name on Windows.
    std::error_code Error;
    const std::filesystem::path File = std::filesystem::weakly_canonical(Absolute, Error);
    for (const std::string_view Mount : {"game://", "engine://"}) {
        const std::string Root = Vfs.ResolveMountedWritePath(std::format("{}scenes", Mount));
        const std::filesystem::path Folder =
            std::filesystem::weakly_canonical(platform::Utf8ToPath(Root).parent_path(), Error);
        const std::filesystem::path Inside = File.lexically_relative(Folder);
        if (!Root.empty() && !Inside.empty() && *Inside.begin() != "..") {
            return std::format("{}{}", Mount, platform::PathToUtf8(Inside));
        }
    }
    return std::string(Typed);
}

}  // namespace plana::editor
