// Reads every committed JSON file of engine:// and game:// with the reader the running game uses.

#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/ai/Behavior.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/audio/SoundCue.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/core/Result.h"
#include "plana/core/UnknownName.h"
#include "plana/gameplay/Interaction.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/Runtime.h"
#include "plana/runtime/SequenceFormat.h"
#include "plana/ui/UiComponents.h"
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
    constexpr std::array<std::string_view, 7> Suffixes = {
        ".material.json",
        ".cook.json",
        ".avatar.json",
        core::WaterFlowFileSuffix,
        core::SeaShoreFileSuffix,
        core::TerrainFileSuffix,
        core::PlaytestFileSuffix,
    };
    return Path.contains("://cooked/") || Path.starts_with(core::EditorUiPathPrefix) ||
        std::ranges::any_of(Suffixes, [Path](std::string_view Suffix) {
               return Path.ends_with(Suffix);
           });
}

[[nodiscard]] core::Result<void> CheckInputPrompts(
    const core::Json& Screen,
    const platform::InputBindingsParams& Bindings
) {
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json& Prompt = Entity["components"][ui::InputPromptComponent::DescribeType().Name];
        const core::StringId Action = core::StringId::FromText(Prompt.StringOr("action"));
        if (Action.IsEmpty()) {
            continue;
        }
        if (core::Result<void> Checked = Bindings.CheckActionName(Action); !Checked) {
            return core::Fail(std::move(Checked).error().WithContext("'InputPrompt'"));
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckPrefabInteractions(
    const world::PrefabTemplate& Prefab,
    const platform::InputBindingsParams& Bindings
) {
    const core::TypeDescriptor& Type = gameplay::InteractableComponent::DescribeType();
    for (const world::PrefabEntity& Entity : Prefab.Entities) {
        const core::Json* const Fields = Entity.Components.Find(Type.Name);
        if (Fields == nullptr) {
            continue;
        }
        gameplay::InteractableComponent Interactable;
        core::Result<void> Checked = Type.PatchFromJson(&Interactable, *Fields, core::FieldFilter::Saved);
        if (Checked) {
            Checked = gameplay::CheckInteractionActions(Interactable, Bindings);
        }
        if (!Checked) {
            return Checked;
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckSceneInteractions(
    const world::World& Scene,
    const platform::InputBindingsParams& Bindings
) {
    core::Result<void> Checked;
    Scene.Each<gameplay::InteractableComponent>([&](world::EntityId,
                                                    const gameplay::InteractableComponent& Interactable) {
        if (Checked) {
            Checked = gameplay::CheckInteractionActions(Interactable, Bindings);
        }
    });
    return Checked;
}

// The files are compared by their listed names, because Windows opens a file whose name differs in upper and lower
// case.
class ContentPaths {
public:
    ContentPaths(const platform::VirtualFileSystem& InVfs, const asset::AssetManager& InAssets)
        : Vfs(InVfs)
        , Assets(InAssets) {
        for (const std::string_view Root : {"engine://", "game://"}) {
            std::ranges::move(Vfs.ListFiles(Root, "", true), std::inserter(Files, Files.end()));
        }
    }

    [[nodiscard]] const std::set<std::string>& GetFiles() const noexcept {
        return Files;
    }

    [[nodiscard]] core::Result<void> CheckPathsIn(const core::Json& Value) const {
        std::set<std::string> Missing;
        CollectMissing(Value, Missing);
        if (Missing.empty()) {
            return {};
        }
        std::string List;
        for (const std::string& Path : Missing) {
            List += std::format("{}'{}'", List.empty() ? "" : ", ", Path);
        }
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("no such file or cooked asset (upper and lower case count): {}", List)
        );
    }

private:
    [[nodiscard]] bool Exists(const std::string& Path) const {
        const std::string Cooked = Assets.ResolveCookedPath(Path);
        return Files.contains(Path) || (Cooked != Path && Vfs.Exists(Cooked)) ||
            Assets.FindCookedModel(Path) != nullptr ||
            std::ranges::contains(asset::BuiltinPrimitiveMeshPaths, std::string_view(Path)) ||
            std::ranges::contains(asset::BuiltinMaterialPaths, std::string_view(Path));
    }

    void CollectMissing(const core::Json& Value, std::set<std::string>& OutMissing) const {
        if (const std::string* const Text = Value.AsString(); Text != nullptr) {
            if ((Text->starts_with("engine://") || Text->starts_with("game://")) && !Exists(*Text)) {
                OutMissing.insert(*Text);
            }
            return;
        }
        for (const core::Json& Element : Value.Elements()) {
            CollectMissing(Element, OutMissing);
        }
        for (const auto& [Key, Member] : Value.Members()) {
            CollectMissing(Member, OutMissing);
        }
    }

    const platform::VirtualFileSystem& Vfs;
    const asset::AssetManager& Assets;
    std::set<std::string> Files;
};

}  // namespace

ContentCheck Runtime::CheckContent() const {
    const world::World& Active = Self->ActiveWorld;
    const auto& Bindings = Active.GetTuning<platform::InputBindingsParams>();
    const std::array Kinds{
        JsonFileKind{
            .Suffix = core::PrefabFileSuffix,
            .Check =
                [this, &Active, &Bindings](std::string_view Path, const core::Json&) {
                    const auto Read = world::ReadPrefabFile(Active, Self->Vfs, core::PrefabPath(core::PathText{Path}));
                    return Read ? CheckPrefabInteractions(*Read, Bindings) : core::Fail(Read.error());
                }
        },
        JsonFileKind{
            .Suffix = ".scene.json",
            .Check =
                [&Active, &Bindings](std::string_view, const core::Json& Root) {
                    world::World Trial(Active.GetDeterministicSeed());
                    Active.CloneRegisteredComponentsTo(Trial);
                    Trial.SetPrefabs(Active.GetPrefabs());
                    const core::Result<void> Loaded = world::SceneSerializer::FromJson(Trial, Root);
                    return Loaded ? CheckSceneInteractions(Trial, Bindings) : Loaded;
                }
        },
        JsonFileKind{
            .Suffix = core::UiScreenFileSuffix,
            .Check =
                [this, &Bindings](std::string_view Path, const core::Json& Root) {
                    const core::Result<void> Screen = Self->Ui->CheckScreen(Path, Root);
                    return Screen ? CheckInputPrompts(Root, Bindings) : Screen;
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
    const ContentPaths Paths(Self->Vfs, Self->Assets);
    for (const std::string& Path : Paths.GetFiles()) {
        if (!Path.ends_with(".json") || IsReadElsewhere(Path)) {
            continue;
        }
        ++Result.CheckedFiles;
        const core::Result<core::Json> Json = Self->Vfs.ReadJson(Path);
        if (!Json) {
            Report(Path, Json.error());
            continue;
        }
        const auto Kind = std::ranges::find_if(
            Kinds,
            [&Path](std::string_view Suffix) {
                return Path.ends_with(Suffix);
            },
            &JsonFileKind::Suffix
        );
        const bool IsStringTable = Path.contains("://localization/") || Path.starts_with(ui::EditorStringTableFolder);
        core::Result<void> Checked;
        if (Kind != Kinds.end()) {
            Checked = Kind->Check(Path, *Json);
        } else if (Path.contains("://tuning/")) {
            Checked = CheckTuning(Active, Path, *Json);
        } else if (IsStringTable) {
            Checked = CheckStringTable(*Json);
        } else if (!std::ranges::contains(ui::UiStyleFiles, std::string_view(Path))) {
            Checked = core::Fail(
                core::ErrorCode::NotFound,
                "nothing in the engine reads this file: neither its name's ending nor its folder is a known one"
            );
        }
        // A text that players read may show a path as an example.
        if (Checked && !IsStringTable) {
            Checked = Paths.CheckPathsIn(*Json);
        }
        if (!Checked) {
            Report(Path, Checked.error());
        }
    }
    // One style can fill in what the other file leaves out, so the files are read together.
    if (const core::Result<void> Styles = Self->Ui->CheckStyles(); !Styles) {
        Report("UI styles", Styles.error());
    }
    return Result;
}

}  // namespace plana::runtime
