#include "ViewMenu.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include "Shortcuts.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

namespace plana::devtools {

namespace {

using render::VisualizationMode;

struct VisualizationMenuEntry {
    VisualizationMode Mode = VisualizationMode::Lit;
    // Alt+<Key> selects the mode; ImGuiKey_None for none. Numbers follow Unreal's viewport view modes.
    ImGuiKey Key = ImGuiKey_None;
    // Draws a separator above this entry (start of a group).
    bool StartsGroup = false;
};

// Menu order and groups: lighting, material, geometry, performance, Toon. A mode missing here is still listed at the
// end of the menu (from the reflected enum), so adding a mode never hides it.
constexpr std::array<VisualizationMenuEntry, 22> MenuEntries = {{
    {.Mode = VisualizationMode::Lit, .Key = ImGuiKey_4},
    {.Mode = VisualizationMode::Unlit, .Key = ImGuiKey_3},
    {.Mode = VisualizationMode::DetailLighting, .Key = ImGuiKey_5},
    {.Mode = VisualizationMode::LightingOnly, .Key = ImGuiKey_6},
    {.Mode = VisualizationMode::CsmCascades},
    {.Mode = VisualizationMode::ScreenOcclusion},
    {.Mode = VisualizationMode::ScreenReflections},
    {.Mode = VisualizationMode::BaseColor, .StartsGroup = true},
    {.Mode = VisualizationMode::WorldNormal},
    {.Mode = VisualizationMode::OrmMaterial},
    {.Mode = VisualizationMode::Roughness},
    {.Mode = VisualizationMode::Metallic},
    {.Mode = VisualizationMode::ShadingModel},
    {.Mode = VisualizationMode::Wireframe, .Key = ImGuiKey_2, .StartsGroup = true},
    {.Mode = VisualizationMode::MeshLod},
    {.Mode = VisualizationMode::SceneDepth},
    {.Mode = VisualizationMode::MotionVectors},
    {.Mode = VisualizationMode::LightComplexity, .Key = ImGuiKey_7, .StartsGroup = true},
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

// The DevTools edit of the "render" tuning domain, sent through Runtime::PatchTuning like its Tuning panel fields.
void EditRender(runtime::Runtime& Engine, const std::function<void(render_extract::RenderTuningParams&)>& Edit) {
    render_extract::RenderTuningParams Copy = RenderParams(Engine);
    Edit(Copy);
    (void)Engine.PatchTuning(
        render_extract::RenderTuningParams::TuningName,
        render_extract::RenderTuningParams::DescribeType().ToJson(&Copy, core::FieldFlags::LiveTunable)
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

void DrawVisualizationModeItems(runtime::Runtime& Engine) {
    const VisualizationMode Current = RenderParams(Engine).VisualizationMode;
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (Entry.StartsGroup) {
            ImGui::Separator();
        }
        const std::string Shortcut = Entry.Key == ImGuiKey_None ? std::string{} : KeyChordLabel(ModeChord(Entry));
        if (ImGui::MenuItem(
                ModeName(Entry.Mode),
                Shortcut.empty() ? nullptr : Shortcut.c_str(),
                Current == Entry.Mode
            )) {
            SetMode(Engine, Entry.Mode);
        }
    }
    const core::FieldDescriptor* Field = FindVisualizationField();
    if (Field == nullptr) {
        return;
    }
    bool SeparatorDrawn = false;
    for (const core::EnumEntry& Option : Field->EnumOptions) {
        if (IsListed(Option.Value)) {
            continue;
        }
        if (!SeparatorDrawn) {
            ImGui::Separator();
            SeparatorDrawn = true;
        }
        const auto Mode = static_cast<VisualizationMode>(Option.Value);
        if (ImGui::MenuItem(Option.Name.c_str(), nullptr, Current == Mode)) {
            SetMode(Engine, Mode);
        }
    }
}

const world::DebugDrawParams& ShownDebugDraw(const runtime::Runtime& Engine) {
    return Engine.GetWorld().GetTuning<world::DebugDrawParams>();
}

// The DevTools edit of the "debug_draw" tuning domain, sent through Runtime::PatchTuning.
void SetDebugDraw(runtime::Runtime& Engine, const world::DebugDrawParams& Shown) {
    (void)Engine.PatchTuning(
        world::DebugDrawParams::TuningName,
        world::DebugDrawParams::DescribeType().ToJson(&Shown, core::FieldFlags::LiveTunable)
    );
}

void ShowFlagItem(runtime::Runtime& Engine, const char* Label, bool world::DebugDrawParams::* Flag) {
    world::DebugDrawParams Shown = ShownDebugDraw(Engine);
    if (ImGui::MenuItem(Label, nullptr, &(Shown.*Flag))) {
        SetDebugDraw(Engine, Shown);
    }
}

}  // namespace

void DrawViewMenu(runtime::Runtime& Engine) {
    if (!ImGui::BeginMenu("View")) {
        return;
    }
    if (ImGui::BeginMenu("Visualization Mode")) {
        DrawVisualizationModeItems(Engine);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Show")) {
        using Params = world::DebugDrawParams;
        ShowFlagItem(Engine, "Physics Colliders", &Params::PhysicsColliders);
        ShowFlagItem(Engine, "Physics Contacts", &Params::PhysicsContacts);
        ShowFlagItem(Engine, "Physics Velocities", &Params::PhysicsVelocities);
        ShowFlagItem(Engine, "Physics Constraints", &Params::PhysicsConstraints);
        ShowFlagItem(Engine, "Humanoid Skeleton", &Params::HumanoidSkeleton);
        ShowFlagItem(Engine, "Locomotion Debug", &Params::Locomotion);
        ShowFlagItem(Engine, "Player Starts", &Params::PlayerStarts);
        ShowFlagItem(Engine, "World Origin Axes", &Params::WorldOriginAxes);
        ImGui::EndMenu();
    }
    ImGui::EndMenu();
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

void HandleViewHotkeys(runtime::Runtime& Engine) {
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (Entry.Key != ImGuiKey_None && WasChordPressed(ModeChord(Entry), false)) {
            SetMode(Engine, Entry.Mode);
        }
    }
}

void AppendViewShortcuts(std::vector<ShortcutInfo>& Out) {
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (Entry.Key != ImGuiKey_None) {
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

}  // namespace plana::devtools
