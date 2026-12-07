#include "ViewMenu.h"

#include <imgui.h>

#include <array>
#include <string>
#include <vector>

#include "Shortcuts.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EngineTuningStore.h"

namespace plana::devtools {

namespace {

using world::TuningVisualizationMode;

struct VisualizationMenuEntry {
    TuningVisualizationMode Mode = TuningVisualizationMode::Lit;
    // Alt+<Key> selects the mode; ImGuiKey_None for none. Numbers follow Unreal's viewport view modes.
    ImGuiKey Key = ImGuiKey_None;
    // Draws a separator above this entry (start of a group).
    bool StartsGroup = false;
};

// Menu order and groups: lighting, material, geometry, performance, Toon. A mode missing here is still listed at the
// end of the menu (from the reflected enum), so adding a mode never hides it.
constexpr std::array<VisualizationMenuEntry, 21> MenuEntries = {{
    {.Mode = TuningVisualizationMode::Lit, .Key = ImGuiKey_4},
    {.Mode = TuningVisualizationMode::Unlit, .Key = ImGuiKey_3},
    {.Mode = TuningVisualizationMode::DetailLighting, .Key = ImGuiKey_5},
    {.Mode = TuningVisualizationMode::LightingOnly, .Key = ImGuiKey_6},
    {.Mode = TuningVisualizationMode::CsmCascades},
    {.Mode = TuningVisualizationMode::ScreenOcclusion},
    {.Mode = TuningVisualizationMode::BaseColor, .StartsGroup = true},
    {.Mode = TuningVisualizationMode::WorldNormal},
    {.Mode = TuningVisualizationMode::OrmMaterial},
    {.Mode = TuningVisualizationMode::Roughness},
    {.Mode = TuningVisualizationMode::Metallic},
    {.Mode = TuningVisualizationMode::ShadingModel},
    {.Mode = TuningVisualizationMode::Wireframe, .Key = ImGuiKey_2, .StartsGroup = true},
    {.Mode = TuningVisualizationMode::MeshLod},
    {.Mode = TuningVisualizationMode::SceneDepth},
    {.Mode = TuningVisualizationMode::MotionVectors},
    {.Mode = TuningVisualizationMode::LightComplexity, .Key = ImGuiKey_7, .StartsGroup = true},
    {.Mode = TuningVisualizationMode::ToonRamp, .StartsGroup = true},
    {.Mode = TuningVisualizationMode::ToonShadow},
    {.Mode = TuningVisualizationMode::ToonFaceSdf},
    {.Mode = TuningVisualizationMode::PartRole},
}};

KeyChord ModeChord(const VisualizationMenuEntry& Entry) {
    return {.Key = Entry.Key, .Alt = true};
}

const core::FieldDescriptor* FindVisualizationField() {
    return world::EngineTuningParams::DescribeType().FindField("visualization_mode");
}

const char* ModeName(TuningVisualizationMode Mode) {
    if (const core::FieldDescriptor* Field = FindVisualizationField()) {
        for (const core::EnumEntry& Option : Field->EnumOptions) {
            if (Option.Value == static_cast<i64>(Mode)) {
                return Option.Name.c_str();
            }
        }
    }
    return "?";
}

void SetMode(world::EngineTuningStore& Tuning, TuningVisualizationMode Mode) {
    if (Tuning.GetEngineParams().VisualizationMode == Mode) {
        return;
    }
    Tuning.EditEngineParams([Mode](world::EngineTuningParams& Params) {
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

void DrawVisualizationModeItems(world::EngineTuningStore& Tuning) {
    const TuningVisualizationMode Current = Tuning.GetEngineParams().VisualizationMode;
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
            SetMode(Tuning, Entry.Mode);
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
        const auto Mode = static_cast<TuningVisualizationMode>(Option.Value);
        if (ImGui::MenuItem(Option.Name.c_str(), nullptr, Current == Mode)) {
            SetMode(Tuning, Mode);
        }
    }
}

void ShowFlagItem(world::EngineTuningStore& Tuning, const char* Label, bool world::EngineTuningParams::* Flag) {
    bool Value = Tuning.GetEngineParams().*Flag;
    if (ImGui::MenuItem(Label, nullptr, &Value)) {
        Tuning.EditEngineParams([Flag, Value](world::EngineTuningParams& Params) {
            Params.*Flag = Value;
        });
    }
}

}  // namespace

void DrawViewMenu(world::EngineTuningStore& Tuning) {
    if (!ImGui::BeginMenu("View")) {
        return;
    }
    if (ImGui::BeginMenu("Visualization Mode")) {
        DrawVisualizationModeItems(Tuning);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Show")) {
        using Params = world::EngineTuningParams;
        ShowFlagItem(Tuning, "Physics Colliders", &Params::DrawPhysicsColliders);
        ShowFlagItem(Tuning, "Physics Contacts", &Params::DrawPhysicsContacts);
        ShowFlagItem(Tuning, "Physics Velocities", &Params::DrawPhysicsVelocities);
        ShowFlagItem(Tuning, "Physics Constraints", &Params::DrawPhysicsConstraints);
        ShowFlagItem(Tuning, "Humanoid Skeleton", &Params::DrawHumanoidSkeleton);
        ShowFlagItem(Tuning, "World Origin Axes", &Params::DrawWorldOriginAxes);
        ImGui::EndMenu();
    }
    ImGui::EndMenu();
}

void HandleViewHotkeys(world::EngineTuningStore& Tuning) {
    for (const VisualizationMenuEntry& Entry : MenuEntries) {
        if (Entry.Key != ImGuiKey_None && WasChordPressed(ModeChord(Entry), false)) {
            SetMode(Tuning, Entry.Mode);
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

const char* GetVisualizationModeBadge(const world::EngineTuningStore& Tuning) {
    const TuningVisualizationMode Current = Tuning.GetEngineParams().VisualizationMode;
    return Current == TuningVisualizationMode::Lit ? "" : ModeName(Current);
}

}  // namespace plana::devtools
