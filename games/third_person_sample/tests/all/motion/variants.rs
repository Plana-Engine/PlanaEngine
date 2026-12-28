//! Setups of the player's animation: `tests/motion_variants/`, and experiments in `scratch/variants/<name>/`.

use std::path::{Path, PathBuf};

use plana_anim::components::{AnimationGraphPlayer, Animator};
use plana_anim::engine::AnimationEngine;
use plana_anim::spring_bone::SpringBoneTuning;
use plana_core::error::{Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::FieldFilter;
use plana_physics::character::CharacterMovement;

use crate::session::Session;

const FILE_SUFFIX: &str = ".variant.json";

pub struct MotionVariant {
    /// The name of its file.
    pub id: String,
    pub title: String,
    /// Leaves the stairs and slopes out of what is measured.
    pub flat_only: bool,
    player_components: Json,
    tuning_patches: Vec<TuningPatch>,
    graph_patch: Json,
}

struct TuningPatch {
    domain: String,
    fields: Json,
}

fn object_at(object: &JsonObjectReader, key: &str) -> Result<Json> {
    let value = object.find(key).cloned().unwrap_or_else(Json::object);
    if value.is_object() {
        Ok(value)
    } else {
        Err(object.error(key, "must be an object"))
    }
}

pub fn committed_folder() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/motion_variants")
}

impl MotionVariant {
    fn parse(root: &Json, id: &str) -> Result<Self> {
        read_object(root, id, |variant| {
            Ok(Self {
                id: id.to_owned(),
                title: variant.required("title")?,
                flat_only: variant.get_or_default("flat_only")?,
                player_components: object_at(variant, "player_components")?,
                tuning_patches: variant.array("tuning_patches", |patch| {
                    let fields = object_at(patch, "fields")?;
                    if fields.is_empty() {
                        return Err(patch.error("fields", "names no field"));
                    }
                    Ok(TuningPatch {
                        domain: patch.required("domain")?,
                        fields,
                    })
                })?,
                graph_patch: object_at(variant, "graph_patch")?,
            })
        })
    }

    /// All of a folder, sorted by name.
    ///
    /// # Panics
    /// When a file is wrong; the message names it.
    pub fn read_folder(folder: &Path) -> Vec<Self> {
        let files = std::fs::read_dir(folder);
        let files = files.unwrap_or_else(|error| panic!("{}: {error}", folder.display()));
        let names = files.filter_map(|file| file.ok()?.file_name().into_string().ok());
        let mut names: Vec<String> = names.filter(|name| name.ends_with(FILE_SUFFIX)).collect();
        names.sort();
        let variants = names.iter().map(|name| {
            let text = std::fs::read(folder.join(name)).expect(name);
            let root = Json::parse(&text).expect(name);
            Self::parse(&root, name.trim_end_matches(FILE_SUFFIX)).expect(name)
        });
        variants.collect()
    }
    pub fn committed(id: &str) -> Self {
        let mut variants = Self::read_folder(&committed_folder()).into_iter();
        variants.find(|variant| variant.id == id).unwrap()
    }

    pub fn apply(&self, session: &mut Session) -> Result<()> {
        let player = session.player;
        let world = session.world_and_edits().0;
        world
            .patch_components_json(player, &self.player_components, FieldFilter::Editable)
            .context(format!("{}: player_components", self.id))?;
        if !self.graph_patch.is_empty() {
            let path = session.get::<AnimationGraphPlayer>(player).graph.clone();
            let path = path.expect("the player plays a graph");
            let mut graph = session.files().read_json(path.as_str())?;
            graph.merge(&self.graph_patch);
            let world = session.world_and_edits().0;
            let engine = world.service_mut::<AnimationEngine>().unwrap();
            let set = engine.graphs.set_json(path.as_str(), &graph);
            set.context(format!("{}: graph_patch", self.id))?;
        }
        for patch in &self.tuning_patches {
            let patched = session.patch_tuning(&patch.domain, &patch.fields);
            patched.context(format!("{}: tuning_patches: {}", self.id, patch.domain))?;
        }
        Ok(())
    }
}

fn parse(text: &str) -> Result<MotionVariant> {
    MotionVariant::parse(&Json::parse(text.as_bytes()).unwrap(), "made_up")
}

#[test]
fn every_committed_variant_reads() {
    let variants = MotionVariant::read_folder(&committed_folder());
    let ids: Vec<&str> = variants.iter().map(|variant| &*variant.id).collect();
    let expected = [
        "hybrid_o3de",
        "motion_matching_o3de",
        "motion_matching_o3de_follow",
        "scene",
    ];
    assert_eq!(ids, expected);
}

#[test]
fn a_variant_file_names_its_mistake() {
    let right =
        r#"{"title": "t", "flat_only": true, "graph_patch": {"blend_weight_half_life_sec": 0.1}}"#;
    assert!(parse(right).unwrap().flat_only);
    for (text, named) in [
        (r#"{"title": "t", "flat_onyl": true}"#, "flat_onyl"),
        (
            r#"{"title": "t", "player_components": []}"#,
            "player_components",
        ),
        (r#"{"title": "t", "graph_patch": []}"#, "graph_patch"),
        (r#"{"flat_only": true}"#, "title"),
        (
            r#"{"title": "t", "tuning_patches": [{"domain": "spring_bone"}]}"#,
            "fields",
        ),
    ] {
        let error = parse(text).err().unwrap().message;
        assert!(error.contains(named), "{error}");
    }
}

#[test]
fn a_variant_sets_the_fields_of_the_player_and_patches_the_graph_it_plays() {
    const GRAPH: &str = "engine://animation_graphs/humanoid_hybrid.animgraph.json";
    let mut session = Session::new();
    let patched = r#"{
        "title": "t",
        "player_components": {
            "AnimationGraphPlayer": {"graph": "engine://animation_graphs/humanoid_hybrid.animgraph.json"},
            "Animator": {"transition_half_life_sec": 0.125},
            "CharacterMovement": {"turn_speed_deg_per_sec": 123.0}
        },
        "tuning_patches": [{"domain": "spring_bone", "fields": {"reference_rate_hz": 21.0}}],
        "graph_patch": {"blend_weight_half_life_sec": 0.25}
    }"#;
    parse(patched).unwrap().apply(&mut session).unwrap();
    let player = session.player;
    assert_eq!(
        session.get::<AnimationGraphPlayer>(player).graph.as_deref(),
        Some(GRAPH)
    );
    assert_eq!(
        session.get::<Animator>(player).transition_half_life_sec,
        0.125
    );
    let movement = session.get::<CharacterMovement>(player);
    assert_eq!(movement.turn_speed_deg_per_sec, 123.0);
    let engine = session.world.service::<AnimationEngine>().unwrap();
    let graph = engine.graphs.find(GRAPH).unwrap();
    assert_eq!(graph.blend_weight_half_life_sec, 0.25);
    let tuning = session.world.tuning::<SpringBoneTuning>();
    assert_eq!(tuning.reference_rate_hz, 21.0);

    for (key, wrong) in [
        ("graph_patch", r#"{"no_such_field": 1}"#),
        ("player_components", r#"{"Animator": {"no_such_field": 1}}"#),
        (
            "tuning_patches",
            r#"[{"domain": "no_such_domain", "fields": {"a": 1}}]"#,
        ),
    ] {
        let variant = parse(&format!(r#"{{"title": "t", "{key}": {wrong}}}"#)).unwrap();
        let error = variant.apply(&mut session).unwrap_err().message;
        assert!(error.contains(key), "{error}");
    }
}
