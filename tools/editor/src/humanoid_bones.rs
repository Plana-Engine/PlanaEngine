//! The Humanoid Bones section of Details: which joint of the selected character's model is which humanoid bone.

use std::ops::RangeInclusive;

use log::warn;
use plana_agent::EditSource;
use plana_asset::asset_manager::AssetManager;
use plana_asset::humanoid::BoneId;
use plana_core::NamedEnum as _;
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::file_name;
use plana_core::string_id::StringId;
use plana_world::components::Mesh;
use plana_world::entity::EntityId;

use crate::context::EditorContext;
use crate::dialogs::{DialogChoice, Picker};
use crate::fields::{EditorFieldItem, FieldRows, Level, RowSource, row_file};
use crate::names::space_words;
use crate::selection::is_under;

const SECTION: &str = "Humanoid Bones";

const GROUPS: [(&str, &str, RangeInclusive<BoneId>); 3] = [
    (
        "Body",
        "editor.bones.body",
        BoneId::Hips..=BoneId::RightHand,
    ),
    (
        "Left Fingers",
        "editor.bones.left_fingers",
        BoneId::LeftThumbMetacarpal..=BoneId::LeftLittleDistal,
    ),
    (
        "Right Fingers",
        "editor.bones.right_fingers",
        BoneId::RightThumbMetacarpal..=BoneId::RightLittleDistal,
    ),
];

/// The bones of the model that Details shows
#[derive(Default)]
pub(crate) struct HumanoidBones {
    /// `None` without a character.
    inspected: Option<InspectedModel>,
}

struct InspectedModel {
    path: String,
    /// That of the asset manifest then.
    revision: u64,
    /// What `humanoid_inspect` answered; `None` when it failed.
    answer: Option<Json>,
}

/// "leftUpperArm" is "Left Upper Arm".
fn bone_label(bone: BoneId) -> String {
    let mut name = bone.vrm_name().to_owned();
    name[..1].make_ascii_uppercase();
    space_words(&name)
}

/// The skinned model that the mesh is, or is a part of.
fn find_skinned_model(assets: &AssetManager, mesh: &str) -> Option<String> {
    let whole = mesh.rsplit_once('/').map(|(whole, _)| whole);
    let is_skinned = |path: &&str| {
        let model = assets.cooked_model(path);
        model.is_some_and(|model| model.skeleton_path.is_some())
    };
    std::iter::once(mesh)
        .chain(whole)
        .find(is_skinned)
        .map(str::to_owned)
}

/// The model of the character at or under the entity; `None` when there are characters of several models.
fn find_character_model(cx: &EditorContext, selected: EntityId) -> Option<String> {
    let world = cx.world();
    let mut found: Option<String> = None;
    for (entity, mesh) in &world.query::<(EntityId, &Mesh)>() {
        if !is_under(world, entity, selected) {
            continue;
        }
        let path = mesh.mesh_asset_path.as_deref();
        let model = path.and_then(|path| find_skinned_model(cx.runtime().assets(), path));
        if model.is_some() && found.is_some() && model != found {
            return None;
        }
        found = found.or(model);
    }
    found
}

impl HumanoidBones {
    /// Asks again only when the model or its cooked files changed.
    pub(crate) fn inspect(&mut self, cx: &mut EditorContext, selected: EntityId) {
        let Some(path) = find_character_model(cx, selected) else {
            self.inspected = None;
            return;
        };
        let revision = cx.runtime().assets().manifest_revision();
        let known = self.inspected.as_ref();
        if known.is_some_and(|known| known.path == path && known.revision == revision) {
            return;
        }
        let params = json_object! { "model": path.as_str(), "include_joints": true };
        let answer = cx
            .commands
            .invoke("humanoid_inspect", &params, &EditSource::Person);
        if let Err(error) = &answer
            && error.code != ErrorCode::NotFound
        {
            warn!("The bones of '{path}' cannot be shown: {error}");
        }
        self.inspected = Some(InspectedModel {
            path,
            revision,
            answer: answer.ok(),
        });
    }

    /// What the .cook.json says, where an empty name takes the bone away, else what the cooker found.
    fn joint_of(answer: &Json, bone: BoneId) -> Option<&str> {
        let name = bone.vrm_name();
        let set = answer["set_in_file"].get(name);
        let joint = set.unwrap_or_else(|| &answer["bones"][name]);
        joint.as_str().filter(|joint| !joint.is_empty())
    }

    fn add_bone(
        cx: &EditorContext,
        rows: &mut FieldRows,
        answer: &Json,
        bone: BoneId,
        style: &str,
    ) {
        let name = bone.vrm_name();
        let joint = Self::joint_of(answer, bone);
        let is_cooked = answer["bones"][name].as_str() == joint;
        let mut value = joint.map_or_else(|| cx.text("editor.bones.none"), str::to_owned);
        if answer["set_in_file"].contains(name) {
            let note = if is_cooked {
                "editor.bones.set_by_hand"
            } else {
                "editor.bones.not_cooked"
            };
            value = cx.text_with(note, [("joint", value.into())]);
        }
        let item = EditorFieldItem {
            template: row_file("pick"),
            label: bone_label(bone),
            label_style: StringId::new(style),
            tip: name.to_owned(),
            value,
            ..EditorFieldItem::default()
        };
        rows.add_row(RowSource::Bone(bone), item);
    }

    pub(crate) fn add_rows(&self, cx: &EditorContext, rows: &mut FieldRows) {
        let Some(InspectedModel {
            path,
            answer: Some(answer),
            ..
        }) = &self.inspected
        else {
            return;
        };
        let mut missing = Vec::new();
        // A model with no humanoid bone at all is most likely an animal or a prop, which lacks nothing.
        if !answer["bones"].is_empty() {
            let names = answer["missing_required_bones"].elements().iter();
            let bones = names.filter_map(|name| BoneId::parse(name.as_str()?));
            missing.extend(bones.filter(|bone| Self::joint_of(answer, *bone).is_none()));
        }
        let title = cx.text("editor.bones.title");
        let first = rows.len();
        let is_open = rows.add_opener(Level::Section, SECTION.to_owned(), title);
        let note = if missing.is_empty() {
            file_name(path).to_owned()
        } else {
            cx.text_with("editor.bones.missing", [("count", missing.len().into())])
        };
        for header in rows.since(first) {
            header.item.note.clone_from(&note);
        }
        if !is_open {
            return;
        }
        for bone in &missing {
            Self::add_bone(cx, rows, answer, *bone, "editor_error");
        }
        let usual_style = EditorFieldItem::default().label_style;
        for (name, label, bones) in &GROUPS {
            if !rows.add_opener(Level::Group, format!("{SECTION}/{name}"), cx.text(label)) {
                continue;
            }
            for &(_, bone) in BoneId::ALL {
                if bones.contains(&bone) && !missing.contains(&bone) {
                    Self::add_bone(cx, rows, answer, bone, usual_style.text());
                }
            }
        }
    }

    pub(crate) fn pick_joint(&self, cx: &mut EditorContext, bone: BoneId) {
        let inspected = self.inspected.as_ref();
        let Some(answer) = inspected.and_then(|model| model.answer.as_ref()) else {
            return;
        };
        let choice = |label: String, detail: String, joint: Json| DialogChoice {
            label,
            detail,
            tile: None,
            run: Box::new(move |cx, panels| panels.details.bones.save_joint(cx, bone, joint)),
        };
        let find_note = cx.text("editor.bones.find_note");
        let none_note = cx.text("editor.bones.none_note");
        let mut choices = vec![
            choice(cx.text("editor.bones.find"), find_note, Json::Null),
            choice(cx.text("editor.bones.none"), none_note, Json::from("")),
        ];
        for joint in answer["joints"].elements() {
            let Some(name) = joint.as_str() else {
                continue;
            };
            let mut bones = BoneId::ALL.iter().map(|&(_, bone)| bone);
            let used_by = bones.find(|bone| Self::joint_of(answer, *bone) == Some(name));
            let used_by = used_by.map(bone_label).unwrap_or_default();
            choices.push(choice(name.to_owned(), used_by, joint.clone()));
        }
        cx.open_dialog(Picker {
            title: cx.text_with("editor.bones.pick", [("bone", bone_label(bone).into())]),
            confirm: "editor.dialog.pick",
            choices,
            clear: None,
        });
    }

    fn save_joint(&mut self, cx: &mut EditorContext, bone: BoneId, joint: Json) {
        let Some(model) = &self.inspected else {
            return;
        };
        let mut bones = Json::object();
        bones.set(bone.vrm_name(), joint);
        let params = json_object! { "model": model.path.as_str(), "bones": bones };
        let Ok(saved) = cx.invoke("humanoid_set_bones", &params) else {
            return;
        };
        cx.say_with("editor.bones.saved", [("file", saved["file"].clone())]);
        self.inspected = None;
    }
}
