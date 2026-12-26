#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::editor {

// Where a file that has only a name goes.
struct FilePathDefaults {
    std::string_view Mount;
    std::string_view Folder;
    std::string_view Suffix;
};

// The whole path of what a person typed in a dialog's field: "arena" is game://scenes/arena.scene.json. Nothing when it
// names no file.
[[nodiscard]] std::optional<std::string> CompleteFilePath(std::string_view Typed, const FilePathDefaults& Defaults);

// The content path of a file of the open content, such as one copied out of a file manager; anything else as it is.
[[nodiscard]] std::string FindContentPath(const platform::VirtualFileSystem& Vfs, std::string_view Path);

}  // namespace plana::editor
