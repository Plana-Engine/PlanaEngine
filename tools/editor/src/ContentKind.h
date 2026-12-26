#pragma once

#include <string_view>

namespace plana::editor {

// What the Content Browser shows for a file, and what a person can do with it there.
struct ContentKind {
    // The end of its file name, in lower case.
    std::string_view Suffix;
    const char* Label;
    const char* Style;
    // Shown until there is a picture, and for a kind that has none.
    const char* Icon;
    // Has a window or a scene of its own to open.
    bool Opens = false;
    // Can be put into the 3D view.
    bool Places = false;
    bool HasPicture = false;
};

// Nothing for a file that belongs to no game content a person uses by itself.
[[nodiscard]] const ContentKind* FindContentKind(std::string_view Path);

}  // namespace plana::editor
