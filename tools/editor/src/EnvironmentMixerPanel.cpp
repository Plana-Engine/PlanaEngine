#include "EnvironmentMixerPanel.h"

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <utility>

#include "EditorContext.h"
#include "EntityLinkPicker.h"
#include "EntityRows.h"
#include "ValueEditor.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/Components.h"

namespace plana::editor {

const core::TypeDescriptor& EditorEnvironmentMixerResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorEnvironmentMixerResource>("What the Env. Mixer page shows")
            .Field("Rows", &EditorEnvironmentMixerResource::Rows)
            .Build();
    return Descriptor;
}

namespace {

// The light the scene's sun comes from: the first visible DirectionalLight, or the first one while all are hidden.
world::EntityId FindSun(const world::World& WorldRef) {
    world::EntityId First{};
    world::EntityId Shown{};
    WorldRef.Each<world::DirectionalLightComponent, world::GlobalVisibilityComponent>(
        [&](world::EntityId Entity,
            const world::DirectionalLightComponent&,
            const world::GlobalVisibilityComponent& Visibility) {
            if (!First.IsValid()) {
                First = Entity;
            }
            if (Visibility.Visible && !Shown.IsValid()) {
                Shown = Entity;
            }
        }
    );
    return Shown.IsValid() ? Shown : First;
}

}  // namespace

ShellPanel EnvironmentMixerPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/environment_mixer.ui.json",
        .Parent = "details",
        .RegisterResource = &RegisterPanelResource<EditorEnvironmentMixerResource>,
    };
}

void EnvironmentMixerPanel::Update(std::string_view Search, const FieldSections& Sections) {
    if (Editor.Shell.GetSelectedTab("details") != "env_mixer"_id) {
        return;
    }
    Rows = FieldRows{};
    AddLookRows(Sections);
    Rows.KeepMatching(Search);
    Rows.WriteKeys();
    DrawValuePreviews("env_mixer", Rows, Editor.Shell);
    Editor.Shell.GetResource<EditorEnvironmentMixerResource>().Rows = std::move(Rows.Items);
}

void EnvironmentMixerPanel::AddLookRows(const FieldSections& Sections) {
    struct LookSection {
        std::string Label;
        world::EntityId Entity;
        std::string_view Component;
    };
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    // The entities the renderer takes the scene's light from. What a camera does to the picture is in its Details.
    const world::EntityId Sun = FindSun(WorldRef);
    const world::EntityId Sky = WorldRef.Find<world::EnvironmentComponent>();
    const std::array<LookSection, 5> Looks{{
        {.Label = Editor.Translate("editor.env_mixer.sun"),
         .Entity = Sun,
         .Component = world::DirectionalLightComponent::DescribeType().Name},
        {.Label = Editor.Translate("editor.env_mixer.sky"),
         .Entity = Sky,
         .Component = world::EnvironmentComponent::DescribeType().Name},
        {.Label = Editor.Translate("editor.env_mixer.sky_atmosphere"),
         .Entity = Sky,
         .Component = render_extract::SkyAtmosphereComponent::DescribeType().Name},
        {.Label = Editor.Translate("editor.env_mixer.fog"),
         .Entity = Sky,
         .Component = render_extract::FogComponent::DescribeType().Name},
        {.Label = Editor.Translate("editor.env_mixer.toon"),
         .Entity = Sky,
         .Component = render_extract::ToonComponent::DescribeType().Name},
    }};
    for (const LookSection& Look : Looks) {
        if (!WorldRef.IsAlive(Look.Entity)) {
            continue;
        }
        const bool OnlyPreview = Editor.RuntimePtr->IsPreviewStageShown() && WorldRef.IsSpawnedAtRuntime(Look.Entity);
        const std::vector<const world::IComponentPool*> Pools = WorldRef.GetEntityComponentPools(Look.Entity);
        const auto Pool = std::ranges::find(Pools, Look.Component, [](const world::IComponentPool* Candidate) {
            return std::string_view(Candidate->GetTypeDescriptor().Name);
        });
        if (Pool == Pools.end()) {
            if (!OnlyPreview) {
                Rows.AddButton(
                    FieldOwnerKind::Component,
                    Look.Component,
                    FieldButton::Add,
                    Editor.Translate("editor.env_mixer.add", {{"name", Look.Label}})
                );
                Rows.Sources.back().Entity = WorldRef.GetUuid(Look.Entity);
            }
            continue;
        }
        const usize First = Rows.Items.size();
        Rows.AddSection(
            FieldSection{
                .Section = std::format("Env. Mixer/{}", Look.Component),
                .Label = Look.Label,
                .OwnerKind = FieldOwnerKind::Component,
                .Owner = std::string(Look.Component),
                .Entity = WorldRef.GetUuid(Look.Entity),
            },
            (*Pool)->GetTypeDescriptor(),
            (*Pool)->GetRaw(Look.Entity),
            Sections
        );
        Rows.Items[First].Note =
            OnlyPreview ? Editor.Translate("editor.env_mixer.preview_only") : EntityLabel(WorldRef, Look.Entity);
        Rows.OfferReset(First, ReadStartValues(WorldRef, Look.Entity, **Pool));
        ShowEntityLinks(Editor, Rows, First);
        MarkUnsavedFields(Editor, Rows, First);
    }
}

}  // namespace plana::editor
