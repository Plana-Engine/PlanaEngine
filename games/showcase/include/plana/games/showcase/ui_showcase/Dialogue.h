#pragma once

// Dialogue: a talk whose lines appear one letter at a time (TextLayout.visible_ratio). A click first finishes the line,
// then goes on; a line with choices waits for one.

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct DialogueChoice {
    core::StringId Text;
    u32 Next = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DialogueLine {
    core::StringId Speaker;
    core::StringId Text;
    f32 RevealSec = 1.0f;
    u32 Next = 0;
    std::vector<DialogueChoice> Choices;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DialogueComponent {
    std::vector<DialogueLine> Lines;
    u32 Line = 0;
    f32 LineSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DialogueChoiceItem {
    std::string Key;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DialogueResource {
    static constexpr std::string_view ResourceName = "Dialogue";

    std::string SpeakerKey;
    std::string Portrait;
    std::string TextKey;
    f32 VisibleRatio = 0.0f;
    bool Waiting = false;
    std::vector<DialogueChoiceItem> Choices;
    u32 LinePlays = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterDialogueComponents(gameplay::GameComponentRegistrar& Components);
void RegisterDialogueSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
