//! What the 3D Viewport shows instead of, and over, the picture of the game: the Visualization and Show menus.

use log::error;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::NamedEnum as _;
use plana_render::settings::VisualizationMode;
use plana_render_extract::RenderTuning;
use plana_world::debug_draw::DebugDrawParams;
use plana_world::world::Resource as _;

use crate::context::EditorContext;
use crate::menus::MenuRow;
use crate::shortcuts::ShortcutCommand;

/// The rows of the Visualization menu, with a line between the groups.
const MODES: [&[VisualizationMode]; 5] = [
    &[
        VisualizationMode::Lit,
        VisualizationMode::Unlit,
        VisualizationMode::DetailLighting,
        VisualizationMode::LightingOnly,
        VisualizationMode::CsmCascades,
        VisualizationMode::ScreenOcclusion,
        VisualizationMode::ScreenReflections,
    ],
    &[
        VisualizationMode::BaseColor,
        VisualizationMode::WorldNormal,
        VisualizationMode::OrmMaterial,
        VisualizationMode::Roughness,
        VisualizationMode::Metallic,
        VisualizationMode::ShadingModel,
    ],
    &[
        VisualizationMode::Wireframe,
        VisualizationMode::MeshLod,
        VisualizationMode::SceneDepth,
        VisualizationMode::MotionVectors,
    ],
    &[VisualizationMode::LightComplexity],
    &[
        VisualizationMode::ToonTones,
        VisualizationMode::ToonRamp,
        VisualizationMode::ToonShadow,
        VisualizationMode::ToonFaceSdf,
        VisualizationMode::PartRole,
    ],
];

const SHORTCUTS: [(ShortcutCommand, VisualizationMode); 6] = [
    (ShortcutCommand::ViewLit, VisualizationMode::Lit),
    (ShortcutCommand::ViewUnlit, VisualizationMode::Unlit),
    (
        ShortcutCommand::ViewDetailLighting,
        VisualizationMode::DetailLighting,
    ),
    (
        ShortcutCommand::ViewLightingOnly,
        VisualizationMode::LightingOnly,
    ),
    (ShortcutCommand::ViewWireframe, VisualizationMode::Wireframe),
    (
        ShortcutCommand::ViewLightComplexity,
        VisualizationMode::LightComplexity,
    ),
];

/// A row of the Show menu.
struct DebugLines {
    label: &'static str,
    /// Of `DebugDrawParams`
    field: &'static str,
    is_on: fn(&DebugDrawParams) -> bool,
}

const LINES: [DebugLines; 6] = [
    DebugLines {
        label: "editor.show.colliders",
        field: "physics_colliders",
        is_on: |shown| shown.physics_colliders,
    },
    DebugLines {
        label: "editor.show.contacts",
        field: "physics_contacts",
        is_on: |shown| shown.physics_contacts,
    },
    DebugLines {
        label: "editor.show.velocities",
        field: "physics_velocities",
        is_on: |shown| shown.physics_velocities,
    },
    DebugLines {
        label: "editor.show.skeleton",
        field: "humanoid_skeleton",
        is_on: |shown| shown.humanoid_skeleton,
    },
    DebugLines {
        label: "editor.show.locomotion",
        field: "locomotion",
        is_on: |shown| shown.locomotion,
    },
    DebugLines {
        label: "editor.show.origin_axes",
        field: "world_origin_axes",
        is_on: |shown| shown.world_origin_axes,
    },
];
/// The Editor's own, which the key that hides the lines leaves alone.
const GUIDES: [DebugLines; 2] = [
    DebugLines {
        label: "editor.show.player_starts",
        field: "player_starts",
        is_on: |shown| shown.player_starts,
    },
    DebugLines {
        label: "editor.show.cameras",
        field: "cameras",
        is_on: |shown| shown.cameras,
    },
];
const FIRST_SHOWN_LINES: [&str; 2] = ["physics_colliders", "humanoid_skeleton"];

pub(crate) fn list_visualization_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let shown = cx.visualization_mode();
    let mut rows = Vec::new();
    for group in MODES {
        for (place, mode) in group.iter().copied().enumerate() {
            let mut row = MenuRow::new("editor.text", move |cx, _| cx.set_visualization_mode(mode))
                .about(mode.name().to_owned(), mode.name().to_owned());
            let shortcut = SHORTCUTS.iter().find(|(_, known)| *known == mode);
            let chord = shortcut.and_then(|(command, _)| cx.preferences.keys.find_chord(*command));
            row.item.keys = chord.map(|chord| chord.to_string()).unwrap_or_default();
            row.item.checked = mode == shown;
            row.item.group_start = place == 0 && !rows.is_empty();
            rows.push(row);
        }
    }
    rows
}

pub(crate) fn list_show_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let shown = cx.world().tuning::<DebugDrawParams>();
    let [.., origin_axes] = &LINES;
    let [before @ .., _] = &LINES;
    let rows = before.iter().chain(&GUIDES).chain([origin_axes]);
    let rows = rows.map(|lines| {
        let is_on = (lines.is_on)(shown);
        let mut row = MenuRow::new(lines.label, move |cx, _| {
            cx.patch_shown_lines([(lines.field, !is_on)]);
        });
        row.item.checked = is_on;
        row
    });
    rows.collect()
}

impl EditorContext<'_> {
    pub(crate) fn visualization_mode(&self) -> VisualizationMode {
        let render = self.world().tuning::<RenderTuning>();
        render.visualization_mode
    }
    fn set_visualization_mode(&mut self, mode: VisualizationMode) {
        if self.visualization_mode() != mode {
            let patch = json_object! { "visualization_mode": mode.name() };
            self.patch_view_tuning(RenderTuning::RESOURCE_NAME, patch);
        }
    }
    pub(crate) fn show_visualization_of(&mut self, command: ShortcutCommand) {
        if let Some((_, mode)) = SHORTCUTS.iter().find(|(known, _)| *known == command) {
            self.set_visualization_mode(*mode);
        }
    }
    pub(crate) fn cycle_visualization(&mut self) {
        let shown = self.visualization_mode();
        let modes = MODES.iter().copied().flatten().copied();
        let mut after = modes.skip_while(|mode| *mode != shown).skip(1);
        self.set_visualization_mode(after.next().unwrap_or_default());
    }

    fn patch_view_tuning(&mut self, domain: &str, patch: Json) {
        let params = json_object! { "domain": domain, "patch": patch };
        self.run("tuning_patch", &params);
    }
    fn patch_shown_lines(&mut self, shown: impl IntoIterator<Item = (&'static str, bool)>) {
        let mut patch = Json::object();
        for (field, is_on) in shown {
            patch.set(field, is_on);
        }
        self.patch_view_tuning(DebugDrawParams::RESOURCE_NAME, patch);
    }
    /// Hides the debug lines, or brings the hidden ones back.
    pub(crate) fn toggle_debug_lines(&mut self) {
        let params = self.world().tuning::<DebugDrawParams>();
        let shown = LINES.iter().filter(|lines| (lines.is_on)(params));
        let shown: Vec<_> = shown.map(|lines| lines.field).collect();
        if shown.is_empty() {
            let mut hidden = std::mem::take(&mut self.viewport.hidden_lines);
            if hidden.is_empty() {
                hidden = FIRST_SHOWN_LINES.to_vec();
            }
            self.patch_shown_lines(hidden.into_iter().map(|field| (field, true)));
        } else {
            self.patch_shown_lines(shown.iter().map(|field| (*field, false)));
            self.viewport.hidden_lines = shown;
        }
    }
    /// Where players start and what cameras see.
    pub(crate) fn show_guides(&mut self) {
        let mut patch = Json::object();
        for guide in &GUIDES {
            patch.set(guide.field, true);
        }
        let name = DebugDrawParams::RESOURCE_NAME;
        if let Err(error) = self.runtime_mut().patch_tuning(name, &patch) {
            error!("The Editor's guides are not shown: {}", error.message);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_mode_is_in_the_menu_once() {
        for (name, mode) in VisualizationMode::ALL {
            let listed = MODES.iter().copied().flatten();
            assert_eq!(listed.filter(|known| *known == mode).count(), 1, "{name}");
        }
    }
}
