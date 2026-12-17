#include "ViewMenu.h"

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "EditorShell.h"
#include "Shortcuts.h"
#include "plana/core/EnumNames.h"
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
    platform::KeyCode Key = platform::KeyCode::Count;
    bool StartsGroup = false;
};

constexpr std::array<VisualizationMenuEntry, 22> MenuEntries = {{
    {.Mode = VisualizationMode::Lit, .Key = platform::KeyCode::Digit4},
    {.Mode = VisualizationMode::Unlit, .Key = platform::KeyCode::Digit3},
    {.Mode = VisualizationMode::DetailLighting, .Key = platform::KeyCode::Digit5},
    {.Mode = VisualizationMode::LightingOnly, .Key = platform::KeyCode::Digit6},
    {.Mode = VisualizationMode::CsmCascades},
    {.Mode = VisualizationMode::ScreenOcclusion},
    {.Mode = VisualizationMode::ScreenReflections},
    {.Mode = VisualizationMode::BaseColor, .StartsGroup = true},
    {.Mode = VisualizationMode::WorldNormal},
    {.Mode = VisualizationMode::OrmMaterial},
    {.Mode = VisualizationMode::Roughness},
    {.Mode = VisualizationMode::Metallic},
    {.Mode = VisualizationMode::ShadingModel},
    {.Mode = VisualizationMode::Wireframe, .Key = platform::KeyCode::Digit2, .StartsGroup = true},
    {.Mode = VisualizationMode::MeshLod},
    {.Mode = VisualizationMode::SceneDepth},
    {.Mode = VisualizationMode::MotionVectors},
    {.Mode = VisualizationMode::LightComplexity, .Key = platform::KeyCode::Digit7, .StartsGroup = true},
    {.Mode = VisualizationMode::ToonRamp, .StartsGroup = true},
    {.Mode = VisualizationMode::ToonShadow},
    {.Mode = VisualizationMode::ToonFaceSdf},
    {.Mode = VisualizationMode::PartRole},
}};

KeyChord ModeChord(const VisualizationMenuEntry& Entry) {
    return {.Key = Entry.Key, .Alt = true};
}

const render_extract::RenderTuningParams& RenderParams(const runtime::Runtime& Engine) {
    return Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>();
}

void EditRender(runtime::Runtime& Engine, const std::function<void(render_extract::RenderTuningParams&)>& Edit) {
    render_extract::RenderTuningParams Copy = RenderParams(Engine);
    Edit(Copy);
    (void)Engine.PatchTuning(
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

void SetMode(runtime::Runtime& Engine, VisualizationMode Mode) {
    if (RenderParams(Engine).VisualizationMode == Mode) {
        return;
    }
    EditRender(Engine, [Mode](render_extract::RenderTuningParams& Params) {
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

ShellMenuRow ModeRow(runtime::Runtime& Engine, VisualizationMode Mode, std::string Keys, bool GroupStart) {
    return ShellMenuRow{
        .Item =
            EditorMenuItem{
                .Label = "editor.text",
                .Text = ModeName(Mode),
                .Keys = std::move(Keys),
                .Checked = RenderParams(Engine).VisualizationMode == Mode,
                .GroupStart = GroupStart,
            },
        .Run = [&Engine, Mode] {
            SetMode(Engine, Mode);
        },
    };
}

const world::DebugDrawParams& ShownDebugDraw(const runtime::Runtime& Engine) {
    return Engine.GetWorld().GetTuning<world::DebugDrawParams>();
}

void SetDebugDraw(runtime::Runtime& Engine, const world::DebugDrawParams& Shown) {
    (void)Engine.PatchTuning(
        world::DebugDrawParams::TuningName,
        world::DebugDrawParams::DescribeType().ToJson(&Shown, core::FieldFilter::Editable)
    );
}

ShellMenuRow ShowFlagRow(runtime::Runtime& Engine, const char* Label, bool world::DebugDrawParams::* Flag) {
    return ShellMenuRow{
        .Item = EditorMenuItem{.Label = "editor.text", .Text = Label, .Checked = ShownDebugDraw(Engine).*Flag},
        .Run = [&Engine, Flag] {
            world::DebugDrawParams Shown = ShownDebugDraw(Engine);
            Shown.*Flag = !(Shown.*Flag);
            SetDebugDraw(Engine, Shown);
        },
    };
}

}  // namespace

std::vector<ShellMenuRow> ListVisualizationRows(runtime::Runtime& Engine) {
    std::vector<ShellMenuRow> Rows;
    Rows.reserve(MenuEntries.size());
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        Rows.push_back(ModeRow(
            Engine,
            Entry.Mode,
            Entry.Key == platform::KeyCode::Count ? std::string{} : KeyChordLabel(ModeChord(Entry)),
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
        Rows.push_back(ModeRow(Engine, static_cast<VisualizationMode>(Option.Value), {}, !GroupStarted));
        GroupStarted = true;
    }
    return Rows;
}

std::vector<ShellMenuRow> ListShowRows(runtime::Runtime& Engine) {
    using Params = world::DebugDrawParams;
    return {
        ShowFlagRow(Engine, "Physics Colliders", &Params::PhysicsColliders),
        ShowFlagRow(Engine, "Physics Contacts", &Params::PhysicsContacts),
        ShowFlagRow(Engine, "Physics Velocities", &Params::PhysicsVelocities),
        ShowFlagRow(Engine, "Physics Constraints", &Params::PhysicsConstraints),
        ShowFlagRow(Engine, "Humanoid Skeleton", &Params::HumanoidSkeleton),
        ShowFlagRow(Engine, "Locomotion Debug", &Params::Locomotion),
        ShowFlagRow(Engine, "Player Starts", &Params::PlayerStarts),
        ShowFlagRow(Engine, "World Origin Axes", &Params::WorldOriginAxes),
    };
}

void ShowPlayerStarts(runtime::Runtime& Engine) {
    world::DebugDrawParams Shown = ShownDebugDraw(Engine);
    Shown.PlayerStarts = true;
    SetDebugDraw(Engine, Shown);
}

void ToggleDebugDrawing(runtime::Runtime& Engine, world::DebugDrawParams& Hidden) {
    const world::DebugDrawParams Shown = ShownDebugDraw(Engine);
    const auto AnyOn = [](const world::DebugDrawParams& Flags) {
        return Flags.PhysicsColliders || Flags.PhysicsContacts || Flags.PhysicsVelocities || Flags.PhysicsConstraints ||
            Flags.HumanoidSkeleton || Flags.Locomotion || Flags.PlayerStarts || Flags.WorldOriginAxes;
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
    SetDebugDraw(Engine, Next);
}

void CycleVisualizationMode(runtime::Runtime& Engine) {
    const VisualizationMode Current = RenderParams(Engine).VisualizationMode;
    const auto Found = std::ranges::find_if(MenuEntries, [Current](const VisualizationMenuEntry& Entry) {
        return Entry.Mode == Current;
    });
    const bool Last = Found == MenuEntries.end() || std::next(Found) == MenuEntries.end();
    SetMode(Engine, Last ? MenuEntries.front().Mode : std::next(Found)->Mode);
}

void HandleViewHotkeys(runtime::Runtime& Engine, const platform::InputFrame& Input) {
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (Entry.Key != platform::KeyCode::Count && WasChordPressed(Input, ModeChord(Entry))) {
            SetMode(Engine, Entry.Mode);
        }
    }
}

void AppendViewShortcuts(std::vector<ShortcutInfo>& Out) {
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (Entry.Key != platform::KeyCode::Count) {
            Out.push_back(
                {.Group = "View",
                 .Keys = KeyChordLabel(ModeChord(Entry)),
                 .Action = std::string("Visualization: ") + ModeName(Entry.Mode)}
            );
        }
    }
}

const char* GetVisualizationModeBadge(const runtime::Runtime& Engine) {
    const VisualizationMode Current = RenderParams(Engine).VisualizationMode;
    return Current == VisualizationMode::Lit ? "" : ModeName(Current);
}

}  // namespace plana::editor
