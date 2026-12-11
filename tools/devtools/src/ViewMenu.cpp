#include "ViewMenu.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <string>
#include <vector>

#include "Shortcuts.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/runtime/RenderLookTuning.h"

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

const core::FieldDescriptor* FindVisualizationField() {
    return runtime::RenderTuningParams::DescribeType().FindField("visualization_mode");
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

void SetMode(runtime::RenderTuningStore& Tuning, VisualizationMode Mode) {
    if (Tuning.GetParams().VisualizationMode == Mode) {
        return;
    }
    Tuning.EditParams([Mode](runtime::RenderTuningParams& Params) {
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

void DrawVisualizationModeItems(runtime::RenderTuningStore& Tuning) {
    const VisualizationMode Current = Tuning.GetParams().VisualizationMode;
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
        const auto Mode = static_cast<VisualizationMode>(Option.Value);
        if (ImGui::MenuItem(Option.Name.c_str(), nullptr, Current == Mode)) {
            SetMode(Tuning, Mode);
        }
    }
}

void ShowFlagItem(runtime::RenderTuningStore& Tuning, const char* Label, bool runtime::RenderTuningParams::* Flag) {
    bool Value = Tuning.GetParams().*Flag;
    if (ImGui::MenuItem(Label, nullptr, &Value)) {
        Tuning.EditParams([Flag, Value](runtime::RenderTuningParams& Params) {
            Params.*Flag = Value;
        });
    }
}

void DrawQualityItems(runtime::RenderTuningStore& Tuning) {
    const runtime::RenderQuality Current = Tuning.GetParams().Quality;
    for (const runtime::RenderQuality Tier : core::EnumValues<runtime::RenderQuality>) {
        const std::string Label{core::EnumName(Tier)};
        if (ImGui::MenuItem(Label.c_str(), nullptr, Current == Tier) && Current != Tier) {
            Tuning.EditParams([Tier](runtime::RenderTuningParams& Params) {
                Params.Quality = Tier;
            });
        }
    }
}

}  // namespace

void DrawViewMenu(runtime::RenderTuningStore& Tuning) {
    if (!ImGui::BeginMenu("View")) {
        return;
    }
    if (ImGui::BeginMenu("Visualization Mode")) {
        DrawVisualizationModeItems(Tuning);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Quality")) {
        DrawQualityItems(Tuning);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Show")) {
        using Params = runtime::RenderTuningParams;
        ShowFlagItem(Tuning, "Physics Colliders", &Params::DrawPhysicsColliders);
        ShowFlagItem(Tuning, "Physics Contacts", &Params::DrawPhysicsContacts);
        ShowFlagItem(Tuning, "Physics Velocities", &Params::DrawPhysicsVelocities);
        ShowFlagItem(Tuning, "Physics Constraints", &Params::DrawPhysicsConstraints);
        ShowFlagItem(Tuning, "Humanoid Skeleton", &Params::DrawHumanoidSkeleton);
        ShowFlagItem(Tuning, "Locomotion Debug", &Params::DrawLocomotionDebug);
        ShowFlagItem(Tuning, "World Origin Axes", &Params::DrawWorldOriginAxes);
        ImGui::EndMenu();
    }
    ImGui::EndMenu();
}

void ToggleDebugDrawing(runtime::RenderTuningStore& Tuning, DebugDrawFlags& Hidden) {
    const runtime::RenderTuningParams& Current = Tuning.GetParams();
    const DebugDrawFlags Shown{
        .PhysicsColliders = Current.DrawPhysicsColliders,
        .PhysicsContacts = Current.DrawPhysicsContacts,
        .PhysicsVelocities = Current.DrawPhysicsVelocities,
        .PhysicsConstraints = Current.DrawPhysicsConstraints,
        .HumanoidSkeleton = Current.DrawHumanoidSkeleton,
        .WorldOriginAxes = Current.DrawWorldOriginAxes,
    };
    const auto AnyOn = [](const DebugDrawFlags& Flags) {
        return Flags.PhysicsColliders || Flags.PhysicsContacts || Flags.PhysicsVelocities || Flags.PhysicsConstraints ||
            Flags.HumanoidSkeleton || Flags.WorldOriginAxes;
    };
    DebugDrawFlags Next{};
    if (AnyOn(Shown)) {
        Hidden = Shown;
    } else if (AnyOn(Hidden)) {
        Next = Hidden;
    } else {
        Next.PhysicsColliders = true;
        Next.HumanoidSkeleton = true;
    }
    Tuning.EditParams([&Next](runtime::RenderTuningParams& Params) {
        Params.DrawPhysicsColliders = Next.PhysicsColliders;
        Params.DrawPhysicsContacts = Next.PhysicsContacts;
        Params.DrawPhysicsVelocities = Next.PhysicsVelocities;
        Params.DrawPhysicsConstraints = Next.PhysicsConstraints;
        Params.DrawHumanoidSkeleton = Next.HumanoidSkeleton;
        Params.DrawWorldOriginAxes = Next.WorldOriginAxes;
    });
}

void CycleVisualizationMode(runtime::RenderTuningStore& Tuning) {
    const VisualizationMode Current = Tuning.GetParams().VisualizationMode;
    const auto Found = std::ranges::find_if(MenuEntries, [Current](const VisualizationMenuEntry& Entry) {
        return Entry.Mode == Current;
    });
    const bool Last = Found == MenuEntries.end() || std::next(Found) == MenuEntries.end();
    SetMode(Tuning, Last ? MenuEntries.front().Mode : std::next(Found)->Mode);
}

void HandleViewHotkeys(runtime::RenderTuningStore& Tuning) {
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

const char* GetVisualizationModeBadge(const runtime::RenderTuningStore& Tuning) {
    const VisualizationMode Current = Tuning.GetParams().VisualizationMode;
    return Current == VisualizationMode::Lit ? "" : ModeName(Current);
}

}  // namespace plana::devtools
