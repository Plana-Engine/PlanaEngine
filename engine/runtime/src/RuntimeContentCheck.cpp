// Reads every committed JSON file of engine:// and game:// with the reader the running game uses.

#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/ai/Behavior.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/audio/SoundCue.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/core/Result.h"
#include "plana/core/UnknownName.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/Runtime.h"
#include "plana/runtime/SequenceFormat.h"
#include "plana/ui/UiStyle.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

using JsonCheck = std::function<core::Result<void>(std::string_view Path, const core::Json& Root)>;

struct JsonFileKind {
    std::string_view Suffix;
    JsonCheck Check;
};

template <typename FormatTraits>
[[nodiscard]] core::Result<void> CheckFormat(std::string_view Path, const core::Json& Root) {
    if (auto Parsed = FormatTraits::Parse(Root, Path); !Parsed) {
        return core::Fail(std::move(Parsed).error());
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckTuning(
    const world::World& Source,
    std::string_view Path,
    const core::Json& Root
) {
    if (const world::TuningSlot* const Slot = world::FindTuningByFilePath(Source, Path); Slot != nullptr) {
        return world::CheckTuningFileJson(*Slot, Root);
    }
    std::vector<std::string> Paths;
    for (const world::TuningSlot& Slot : Source.GetTunings()) {
        Paths.push_back(world::TuningFilePath(Slot));
    }
    std::ranges::sort(Paths);
    const std::vector<std::string_view> Known(Paths.begin(), Paths.end());
    return core::Fail(core::ErrorCode::NotFound, core::DescribeUnknownName("tuning file", Path, Known));
}

[[nodiscard]] core::Result<void> CheckStringTable(const core::Json& Root) {
    if (core::Result<ui::UiStringTable> Table = ui::UiStringTable::FromJson(Root); !Table) {
        return core::Fail(std::move(Table).error());
    }
    return {};
}

// plana_cooker reads or writes the cooker's files and stops the build at a wrong one. The Editor alone knows the types
// its screens bind, and playtest_run's tools exist only in the agent library.
[[nodiscard]] bool IsReadElsewhere(std::string_view Path) {
    constexpr std::array<std::string_view, 6> Suffixes = {
        ".material.json",
        ".cook.json",
        ".avatar.json",
        core::WaterFlowFileSuffix,
        core::SeaShoreFileSuffix,
        core::PlaytestFileSuffix,
    };
    return Path.contains("://cooked/") || Path.starts_with(core::EditorUiPathPrefix) ||
        std::ranges::any_of(Suffixes, [Path](std::string_view Suffix) {
               return Path.ends_with(Suffix);
           });
}

}  // namespace

ContentCheck Runtime::CheckContent() const {
    const world::World& Active = Self->ActiveWorld;
    const std::array Kinds{
        JsonFileKind{
            .Suffix = core::PrefabFileSuffix,
            .Check =
                [this, &Active](std::string_view Path, const core::Json&) {
                    const auto Read = world::ReadPrefabFile(Active, Self->Vfs, core::PrefabPath(core::PathText{Path}));
                    return Read ? core::Result<void>{} : core::Fail(Read.error());
                }
        },
        JsonFileKind{
            .Suffix = ".scene.json",
            .Check =
                [this, &Active](std::string_view, const core::Json& Root) {
                    world::World Trial(Active.GetDeterministicSeed());
                    Active.CloneRegisteredComponentsTo(Trial);
                    Trial.SetPrefabs(Active.GetPrefabs());
                    return world::SceneSerializer::FromJson(Trial, Root);
                }
        },
        JsonFileKind{
            .Suffix = core::UiScreenFileSuffix,
            .Check =
                [this](std::string_view Path, const core::Json& Root) {
                    return Self->Ui->CheckScreen(Path, Root);
                }
        },
        JsonFileKind{.Suffix = core::AnimationGraphFileSuffix, .Check = CheckFormat<anim::AnimationGraphFormat>},
        JsonFileKind{.Suffix = core::BehaviorFileSuffix, .Check = CheckFormat<ai::BehaviorFormat>},
        JsonFileKind{.Suffix = core::ParticleEffectFileSuffix, .Check = CheckFormat<particles::ParticleEffectFormat>},
        JsonFileKind{.Suffix = core::SequenceFileSuffix, .Check = CheckFormat<SequenceFormat>},
        JsonFileKind{.Suffix = core::SoundCueFileSuffix, .Check = CheckFormat<audio::SoundCueFormat>},
    };

    ContentCheck Result;
    const auto Report = [&Result](std::string_view Path, const core::Error& Problem) {
        Result.Problems.push_back(ContentProblem{.Path = std::string(Path), .Message = Problem.Message});
    };
    for (const std::string_view Root : {"engine://", "game://"}) {
        for (const std::string& Path : Self->Vfs.ListFiles(Root, ".json", true)) {
            if (IsReadElsewhere(Path)) {
                continue;
            }
            ++Result.CheckedFiles;
            const core::Result<core::Json> Json = Self->Vfs.ReadJson(Path);
            if (!Json) {
                Report(Path, Json.error());
                continue;
            }
            core::Result<void> Checked;
            if (const auto Kind = std::ranges::find_if(
                    Kinds,
                    [&Path](std::string_view Suffix) {
                        return Path.ends_with(Suffix);
                    },
                    &JsonFileKind::Suffix
                );
                Kind != Kinds.end()) {
                Checked = Kind->Check(Path, *Json);
            } else if (Path.contains("://tuning/")) {
                Checked = CheckTuning(Active, Path, *Json);
            } else if (Path.contains("://localization/") || Path.starts_with(ui::EditorStringTableFolder)) {
                Checked = CheckStringTable(*Json);
            } else if (!std::ranges::contains(ui::UiStyleFiles, std::string_view(Path))) {
                Checked = core::Fail(
                    core::ErrorCode::NotFound,
                    "nothing in the engine reads this file: neither its name's ending nor its folder is a known one"
                );
            }
            if (!Checked) {
                Report(Path, Checked.error());
            }
        }
    }
    // One style can fill in what the other file leaves out, so the files are read together.
    if (const core::Result<void> Styles = Self->Ui->CheckStyles(); !Styles) {
        Report("UI styles", Styles.error());
    }
    return Result;
}

}  // namespace plana::runtime
