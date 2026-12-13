#pragma once

// Memos: notes lying in the level that the player reads by looking at them and pressing "interact". Reading one
// writes MemoReadMessage (the planned runtime UI shows its Text) and puts it on the reader's MemoLog; the memo stays
// where it lies and can be read again.

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// A note in the level (beside an InteractableComponent and a Collider).
struct MemoComponent {
    // Which memo it is ("night_manager_note").
    core::StringId Memo;
    // What it says, shown on screen.
    std::string Text;
    // Played at the memo when someone reads it.
    core::SoundCuePath ReadSound;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The memos a character has read, in the order it first read them.
struct MemoLogComponent {
    std::vector<core::StringId> Read;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Puts Memo on Log; true the first time (a memo read again is not added twice).
[[nodiscard]] bool AddMemo(MemoLogComponent& Log, core::StringId Memo);

// Registers the memo components and the horror_sample.read_memos system (PostPhysics, after gameplay.interaction,
// while Playing).
void RegisterMemoComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterMemoSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
