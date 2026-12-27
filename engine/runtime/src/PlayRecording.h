#pragma once

#include <optional>
#include <string>
#include <vector>

#include "OtherPlayersTickLog.h"
#include "plana/core/Json.h"
#include "plana/core/PersonId.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/world/SceneEditSet.h"

namespace plana::runtime {

// What the world was made from when the recording began.
struct RecordedStart {
    u64 SimTick = 0;
    std::string ScenePath;
    core::Json Scene = core::Json::MakeObject();
    world::SceneEditSet InstanceEdits;
    core::Json Save;  // null when no save was loaded
    std::vector<std::string> UiScreens;
    core::Json Tuning = core::Json::MakeObject();
    u64 RandomSeed = 0;
    u32 LocalPlayerCount = 1;
    core::PersonId Person;  // who played at slot 0
    core::StringId GameState;
    core::StringId GamePause;
    std::vector<gameplay::SaveSlotItem> SaveSlots;
    core::Json KeptResources = core::Json::MakeObject();  // the game resources that outlive a scene
};

struct ReplayedChange {
    enum class Kind : u8 { Request, TuningPatch, TuningReplace };

    u64 RecordingTick = 0;
    Kind What = Kind::Request;
    std::string Name;  // the request type or the tuning domain
    core::Json Value;
};

struct UnreplayableChange {
    u64 RecordingTick = 0;
    std::string What;
};

[[nodiscard]] core::Json UnreplayableChangesToJson(const std::vector<UnreplayableChange>& Changes);

struct PlayRecording {
    RecordedStart Start;
    InputTickLog Ticks;
    OtherPlayersTickLog OtherPlayerTicks;
    std::vector<ReplayedChange> ReplayedChanges;
    std::vector<UnreplayableChange> UnreplayableChanges;
    f64 FixedTimestepSec = 0.0;
    std::string GameModule;
    core::Json PrefabHashes = core::Json::MakeObject();
    std::string EndStateHash;  // empty when it is not known

    [[nodiscard]] core::Json ToJson() const;
    [[nodiscard]] static core::Result<PlayRecording> FromJson(const core::Json& Root);
};

}  // namespace plana::runtime
