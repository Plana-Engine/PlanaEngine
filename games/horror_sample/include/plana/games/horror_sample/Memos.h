#pragma once

// Memos: notes lying in the level that the player reads by looking at them and pressing "interact". Reading one
// writes MemoReadMessage and puts it on the reader's MemoLog; the memo stays where it lies and can be read again. What
// a memo says is the string-table entry MemoTextKey(Memo) (content/localization/<language>.json); the HUD (Hud.h)
// shows it.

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

struct MemoComponent {
    core::StringId Memo;
    core::SoundCuePath ReadSound;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MemoLogComponent {
    std::vector<core::StringId> Read;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// "memo.<Memo>".
[[nodiscard]] std::string MemoTextKey(core::StringId Memo);
[[nodiscard]] bool AddMemo(MemoLogComponent& Log, core::StringId Memo);

void RegisterMemoComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterMemoSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
