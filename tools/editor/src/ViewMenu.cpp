#include "ViewMenu.h"

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorKeymap.h"
#include "EditorShell.h"
#include "Shortcuts.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

using render::VisualizationMode;

struct VisualizationMenuEntry {
    VisualizationMode Mode = VisualizationMode::Lit;
    std::optional<ShortcutCommand> Shortcut;
    bool StartsGroup = false;
};

constexpr std::array<VisualizationMenuEntry, 22> MenuEntries = {{
    {.Mode = VisualizationMode::Lit, .Shortcut = ShortcutCommand::ViewLit},
    {.Mode = VisualizationMode::Unlit, .Shortcut = ShortcutCommand::ViewUnlit},
    {.Mode = VisualizationMode::DetailLighting, .Shortcut = ShortcutCommand::ViewDetailLighting},
    {.Mode = VisualizationMode::LightingOnly, .Shortcut = ShortcutCommand::ViewLightingOnly},
    {.Mode = VisualizationMode::CsmCascades},
    {.Mode = VisualizationMode::ScreenOcclusion},
    {.Mode = VisualizationMode::ScreenReflections},
    {.Mode = VisualizationMode::BaseColor, .StartsGroup = true},
    {.Mode = VisualizationMode::WorldNormal},
    {.Mode = VisualizationMode::OrmMaterial},
    {.Mode = VisualizationMode::Roughness},
    {.Mode = VisualizationMode::Metallic},
    {.Mode = VisualizationMode::ShadingModel},
    {.Mode = VisualizationMode::Wireframe, .Shortcut = ShortcutCommand::ViewWireframe, .StartsGroup = true},
    {.Mode = VisualizationMode::MeshLod},
    {.Mode = VisualizationMode::SceneDepth},
    {.Mode = VisualizationMode::MotionVectors},
    {.Mode = VisualizationMode::LightComplexity, .Shortcut = ShortcutCommand::ViewLightComplexity, .StartsGroup = true},
    {.Mode = VisualizationMode::ToonRamp, .StartsGroup = true},
    {.Mode = VisualizationMode::ToonShadow},
    {.Mode = VisualizationMode::ToonFaceSdf},
    {.Mode = VisualizationMode::PartRole},
}};

const render_extract::RenderTuningParams& RenderParams(const runtime::Runtime& Engine) {
    return Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>();
}

// Through the command agents call, so the change is an undo step like any other.
void PatchTuning(agent::EditorCommandRegistry& Commands, std::string_view Domain, core::Json Patch) {
    const core::Result<core::Json> Patched = Commands.Invoke(
        "tuning_patch",
        {{"domain", std::string(Domain)}, {"patch", std::move(Patch)}},
        agent::EditSource::Human()
    );
    if (!Patched) {
        PLANA_LOG_ERROR("View setting not changed: {}", Patched.error().Message);
    }
}

void EditRender(
    agent::EditorCommandRegistry& Commands,
    const std::function<void(render_extract::RenderTuningParams&)>& Edit
) {
    render_extract::RenderTuningParams Copy = RenderParams(Commands.GetRuntime());
    Edit(Copy);
    PatchTuning(
        Commands,
        render_extract::RenderTuningParams::TuningName,
        render_extract::RenderTuningParams::DescribeType().ToJson(&Copy, core::FieldFilter::Editable)
    );
}

const core::FieldDescriptor* FindVisualizationField() {
    return render_extract::RenderTuningParams::DescribeType().FindField("visualization_mode");
}

const char* ModeName(VisualizationMode Mode) {
    if (const core::FieldDescriptor* Field = FindVisualizationField()) {
        for (const core::EnumEntry& Option : Field->EnumOptions) {
            if (Option.Value == static_cast<i64>(Mode)) {
                return Option.Name.c_str();
            }
        }
    }
    return "?";
}

void SetMode(agent::EditorCommandRegistry& Commands, VisualizationMode Mode) {
    if (RenderParams(Commands.GetRuntime()).VisualizationMode == Mode) {
        return;
    }
    EditRender(Commands, [Mode](render_extract::RenderTuningParams& Params) {
        Params.VisualizationMode = Mode;
    });
}

bool IsListed(i64 Value) {
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (static_cast<i64>(Entry.Mode) == Value) {
            return true;
        }
    }
    return false;
}

ShellMenuRow ModeRow(
    agent::EditorCommandRegistry& Commands,
    VisualizationMode Mode,
    std::string Keys,
    bool GroupStart
) {
    return ShellMenuRow{
        .Item =
            EditorMenuItem{
                .Label = "editor.text",
                .Text = ModeName(Mode),
                .Keys = std::move(Keys),
                .Checked = RenderParams(Commands.GetRuntime()).VisualizationMode == Mode,
                .GroupStart = GroupStart,
            },
        .Run = [&Commands, Mode] {
            SetMode(Commands, Mode);
        },
    };
}

const world::DebugDrawParams& ShownDebugDraw(const runtime::Runtime& Engine) {
    return Engine.GetWorld().GetTuning<world::DebugDrawParams>();
}

void SetDebugDraw(agent::EditorCommandRegistry& Commands, const world::DebugDrawParams& Shown) {
    PatchTuning(
        Commands,
        world::DebugDrawParams::TuningName,
        world::DebugDrawParams::DescribeType().ToJson(&Shown, core::FieldFilter::Editable)
    );
}

ShellMenuRow ShowFlagRow(
    agent::EditorCommandRegistry& Commands,
    const char* Label,
    bool world::DebugDrawParams::* Flag
) {
    return ShellMenuRow{
        .Item =
            EditorMenuItem{
                .Label = "editor.text",
                .Text = Label,
                .Checked = ShownDebugDraw(Commands.GetRuntime()).*Flag
            },
        .Run = [&Commands, Flag] {
            world::DebugDrawParams Shown = ShownDebugDraw(Commands.GetRuntime());
            Shown.*Flag = !(Shown.*Flag);
            SetDebugDraw(Commands, Shown);
        },
    };
}

}  // namespace

std::vector<ShellMenuRow> ListVisualizationRows(agent::EditorCommandRegistry& Commands, const EditorKeymap& Keys) {
    std::vector<ShellMenuRow> Rows;
    Rows.reserve(MenuEntries.size());
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        Rows.push_back(ModeRow(
            Commands,
            Entry.Mode,
            Entry.Shortcut.has_value() ? Keys.LabelFor(*Entry.Shortcut) : std::string{},
            Entry.StartsGroup
        ));
    }
    const core::FieldDescriptor* Field = FindVisualizationField();
    if (Field == nullptr) {
        return Rows;
    }
    bool GroupStarted = false;
    for (const core::EnumEntry& Option : Field->EnumOptions) {
        if (IsListed(Option.Value)) {
            continue;
        }
        Rows.push_back(ModeRow(Commands, static_cast<VisualizationMode>(Option.Value), {}, !GroupStarted));
        GroupStarted = true;
    }
    return Rows;
}

std::vector<ShellMenuRow> ListShowRows(agent::EditorCommandRegistry& Commands) {
    using Params = world::DebugDrawParams;
    return {
        ShowFlagRow(Commands, "Physics Colliders", &Params::PhysicsColliders),
        ShowFlagRow(Commands, "Physics Contacts", &Params::PhysicsContacts),
        ShowFlagRow(Commands, "Physics Velocities", &Params::PhysicsVelocities),
        ShowFlagRow(Commands, "Humanoid Skeleton", &Params::HumanoidSkeleton),
        ShowFlagRow(Commands, "Locomotion Debug", &Params::Locomotion),
        ShowFlagRow(Commands, "Player Starts", &Params::PlayerStarts),
        ShowFlagRow(Commands, "Cameras", &Params::Cameras),
        ShowFlagRow(Commands, "World Origin Axes", &Params::WorldOriginAxes),
    };
}

void ShowDefaultEditorGuides(runtime::Runtime& Engine) {
    const core::Result<core::Json> Patched =
        Engine.PatchTuning(world::DebugDrawParams::TuningName, {{"player_starts", true}, {"cameras", true}});
    if (!Patched) {
        PLANA_LOG_ERROR("Editor guides not shown: {}", Patched.error().Message);
    }
}

void ToggleDebugDrawing(agent::EditorCommandRegistry& Commands, world::DebugDrawParams& Hidden) {
    const world::DebugDrawParams Shown = ShownDebugDraw(Commands.GetRuntime());
    const auto AnyOn = [](const world::DebugDrawParams& Flags) {
        return Flags.PhysicsColliders || Flags.PhysicsContacts || Flags.PhysicsVelocities || Flags.HumanoidSkeleton ||
            Flags.Locomotion || Flags.PlayerStarts || Flags.Cameras || Flags.WorldOriginAxes;
    };
    world::DebugDrawParams Next{};
    if (AnyOn(Shown)) {
        Hidden = Shown;
    } else if (AnyOn(Hidden)) {
        Next = Hidden;
    } else {
        Next.PhysicsColliders = true;
        Next.HumanoidSkeleton = true;
    }
    SetDebugDraw(Commands, Next);
}

void CycleVisualizationMode(agent::EditorCommandRegistry& Commands) {
    const VisualizationMode Current = RenderParams(Commands.GetRuntime()).VisualizationMode;
    const auto Found = std::ranges::find_if(MenuEntries, [Current](const VisualizationMenuEntry& Entry) {
        return Entry.Mode == Current;
    });
    const bool Last = Found == MenuEntries.end() || std::next(Found) == MenuEntries.end();
    SetMode(Commands, Last ? MenuEntries.front().Mode : std::next(Found)->Mode);
}

void RunVisualizationShortcut(agent::EditorCommandRegistry& Commands, ShortcutCommand Command) {
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (Entry.Shortcut == Command) {
            SetMode(Commands, Entry.Mode);
        }
    }
}

const char* GetVisualizationModeBadge(const runtime::Runtime& Engine) {
    const VisualizationMode Current = RenderParams(Engine).VisualizationMode;
    return Current == VisualizationMode::Lit ? "" : ModeName(Current);
}

}  // namespace plana::editor
