#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "EditorKeymap.h"

namespace plana::editor {

inline constexpr std::string_view HelpFile = "engine://ui/editor/help.md";

struct HelpLine {
    enum class Kind : u8 {
        Text,
        Heading,
        Bullet,
    };
    Kind Shape = Kind::Text;
    std::string Text;
};

struct HelpTopic {
    std::string Title;
    std::vector<HelpLine> Lines;
};

// The topics of a help file: "# " starts one, "## " is a heading in it, "- " a bullet, and the other lines up to an
// empty one are one paragraph.
[[nodiscard]] std::vector<HelpTopic> ParseHelpTopics(std::string_view Markdown);

// Text with every {keys:save_scene} (EditorShortcut::Name) replaced by the key that row has now.
[[nodiscard]] std::string FillHelpKeys(std::string_view Text, const EditorKeymap& Keys);

}  // namespace plana::editor
