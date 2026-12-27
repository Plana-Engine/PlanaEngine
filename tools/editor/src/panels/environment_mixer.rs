//! The Env. Mixer page: the light and the sky of the scene, without a selection.

use plana_render_extract::{Fog, SkyAtmosphere, Toon};
use plana_ui::resources::UiRequestedAction;
use plana_world::components::{DirectionalLight, Environment, GlobalVisibility};
use plana_world::entity::EntityId;
use plana_world::world::World;
use plana_world::{Reflect, Resource};

use crate::component_rows::{add_component_rows, component_of};
use crate::context::EditorContext;
use crate::fields::{EditorFieldItem, FieldButton, FieldRow, FieldRows, Section, Sections};
use crate::names::entity_label;
use crate::panel::{Panel, PanelAction};
use crate::panels::EditorDetails;

pub(crate) const LIST: &str = "env_mixer_rows";

/// What the Env. Mixer page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorEnvironmentMixer {
    pub rows: Vec<EditorFieldItem>,
}

#[derive(Default)]
pub struct EnvironmentMixer;

/// The light that the scene's sun comes from: the first one that shows, or the first one while all are hidden.
fn find_sun(world: &World) -> Option<EntityId> {
    let lights = world.query::<(EntityId, &GlobalVisibility, &DirectionalLight)>();
    let shown = lights.iter().find(|(_, visibility, _)| visibility.visible);
    shown
        .or_else(|| lights.iter().next())
        .map(|(light, ..)| light)
}

fn list_looks(cx: &EditorContext, search: &str) -> Vec<FieldRow> {
    let world = cx.world();
    // The entities that the renderer takes the scene's light from. What a camera does to the picture is in its Details.
    let sun = find_sun(world);
    let environments = world.query::<(EntityId, &Environment)>();
    let sky = environments.iter().next().map(|(entity, _)| entity);
    let looks = [
        ("editor.env_mixer.sun", sun, DirectionalLight::NAME),
        ("editor.env_mixer.sky", sky, Environment::NAME),
        ("editor.env_mixer.sky_atmosphere", sky, SkyAtmosphere::NAME),
        ("editor.env_mixer.fog", sky, Fog::NAME),
        ("editor.env_mixer.toon", sky, Toon::NAME),
    ];
    let mut rows = FieldRows::new(Sections {
        flipped: &cx.layout.flipped_sections,
        shows_all: !search.is_empty(),
    });
    for (label, entity, component) in looks {
        let Some((entity, pool)) = entity.zip(world.pool_by_name(component)) else {
            continue;
        };
        let label = cx.text(label);
        let owner = component_of(world, entity, component);
        let is_only_preview =
            cx.runtime().is_preview_stage_shown() && world.is_spawned_at_runtime(entity);
        if !pool.contains(entity) {
            if !is_only_preview {
                let label = cx.text_with("editor.env_mixer.add", [("name", label.into())]);
                rows.add_button(owner, FieldButton::Add, label);
            }
            continue;
        }
        let name = format!("Env. Mixer/{component}");
        let section = Section {
            name: &name,
            label,
            owner,
            path: &[],
            is_removable: false,
        };
        let header = rows.len();
        add_component_rows(cx, &mut rows, &section, entity, pool);
        rows.since(header)[0].item.note = if is_only_preview {
            cx.text("editor.env_mixer.preview_only")
        } else {
            entity_label(world, entity)
        };
    }
    rows.finish(search)
}

impl Panel for EnvironmentMixer {
    const SCREEN: &'static str = "engine://editor/ui/panels/environment_mixer.ui.json";
    const PARENT: &'static str = "details";
    type View = EditorEnvironmentMixer;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[];
    const FIELD_LIST: Option<&'static str> = Some(LIST);

    fn run_row_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        if let Some(section) = cx.answer_row(LIST, asked)
            && cx.shell.view::<EditorDetails>().search.is_empty()
        {
            cx.layout.flip_section(&section);
        }
    }

    fn update(&mut self, cx: &mut EditorContext) {
        if cx.front_field_list() != LIST {
            return;
        }
        // The search field over the pages is one for all of them.
        let search = cx.shell.view::<EditorDetails>().search.clone();
        let rows = list_looks(cx, &search);
        let rows = cx.show_rows(LIST, rows);
        *cx.shell.view() = EditorEnvironmentMixer { rows };
    }
}
