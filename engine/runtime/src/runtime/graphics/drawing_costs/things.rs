//! What a scene is made of, and the scene without some of it.

use std::collections::{BTreeMap, BTreeSet};

use plana_core::reflect::NamedEnum;
use plana_render::scene::{LeftOut, ObjectShape, RenderScene, SceneObject};
use plana_render_extract::ParticleInstances;
use plana_world::components::Mesh;
use plana_world::entity::EntityId;
use plana_world::world::World;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
pub enum DrawnKind {
    /// One light.
    Light,
    /// All that play the same effect file, with their lights.
    Effect,
    /// All with the same mesh.
    Mesh,
    /// One of the meshes that far parts of the level were merged into. It belongs to no entity.
    FarMesh,
    /// What the material costs more than a plain one, on all that have it.
    Material,
}

#[derive(Clone, Debug)]
pub struct DrawnThing {
    pub kind: DrawnKind,
    /// The path of its file, or the name of the light.
    pub name: String,
    pub count: usize,
    /// Those it belongs to, as far as there are any.
    pub entities: BTreeSet<EntityId>,
    parts: Parts,
}

#[derive(Clone, Debug, Default)]
struct Parts {
    /// Places in the lists of the scene.
    objects: BTreeSet<usize>,
    lights: BTreeSet<usize>,
    far_lights: bool,
    effect_keys: BTreeSet<u64>,
    material: Option<String>,
}

/// Things of the same kind and name become one.
#[derive(Default)]
struct Things {
    of_name: BTreeMap<(DrawnKind, String), DrawnThing>,
}

impl Things {
    fn add(&mut self, kind: DrawnKind, name: String, entity: Option<EntityId>) -> &mut Parts {
        let key = (kind, name.clone());
        let thing = self.of_name.entry(key).or_insert_with(|| DrawnThing {
            kind,
            name,
            count: 0,
            entities: BTreeSet::new(),
            parts: Parts::default(),
        });
        // A model has several objects.
        if entity.is_none_or(|entity| thing.entities.insert(entity)) {
            thing.count += 1;
        }
        &mut thing.parts
    }
}

fn mesh_name(world: &World, entity: Option<EntityId>, object: &SceneObject) -> String {
    let mesh = entity.and_then(|entity| world.get::<Mesh>(entity));
    if let Some(path) = mesh.and_then(|mesh| mesh.mesh_asset_path.as_ref()) {
        return path.to_string();
    }
    match object.shape {
        ObjectShape::Builtin { mesh, .. } => format!("{mesh:?}"),
        ObjectShape::Cooked(path) => path.to_string(),
        ObjectShape::Sea => "sea".to_owned(),
        ObjectShape::Snow => "snow".to_owned(),
    }
}

/// `materials` are the paths of the drawn ones.
pub(super) fn list_things<'a>(
    world: &World,
    scene: &RenderScene,
    materials: impl Iterator<Item = &'a str>,
) -> Vec<DrawnThing> {
    let mut things = Things::default();
    for (index, object) in scene.objects.iter().enumerate() {
        let entity = EntityId::from_bits(object.entity_id);
        let entity = entity.filter(|&entity| world.entities().is_alive(entity));
        let kind = match object.shape {
            ObjectShape::Cooked(_) if entity.is_none() => DrawnKind::FarMesh,
            _ => DrawnKind::Mesh,
        };
        let parts = things.add(kind, mesh_name(world, entity, object), entity);
        parts.objects.insert(index);
    }
    let mut lights = Vec::new();
    for (index, light) in scene.local_lights.iter().enumerate() {
        if light.effect_key.is_some() {
            continue;
        }
        let entity = EntityId::from_bits(light.entity_id);
        lights.push(DrawnThing {
            kind: DrawnKind::Light,
            name: entity.map_or("", |entity| world.name_of(entity)).to_owned(),
            count: 1,
            entities: entity.into_iter().collect(),
            parts: Parts {
                lights: [index].into(),
                ..Parts::default()
            },
        });
    }
    if !scene.far_lights.is_empty() {
        lights.push(DrawnThing {
            kind: DrawnKind::Light,
            name: "lights of far parts of the level".to_owned(),
            count: scene.far_lights.len(),
            entities: BTreeSet::new(),
            parts: Parts {
                far_lights: true,
                ..Parts::default()
            },
        });
    }
    if let Some(effects) = world.resource::<ParticleInstances>() {
        let drawn: BTreeSet<u64> = scene
            .particle_emitters
            .iter()
            .map(|emitter| emitter.effect_key)
            .collect();
        for effect in effects.by_entity.values() {
            let Some(key) = effect.states.first().map(|state| state.render_key) else {
                continue;
            };
            if let Some(path) = effect.effect_path.as_ref().filter(|_| drawn.contains(&key)) {
                let entity = world.entities().find_by_uuid(effect.entity);
                let parts = things.add(DrawnKind::Effect, path.to_string(), entity);
                parts.effect_keys.insert(key);
            }
        }
    }
    for path in materials {
        let parts = things.add(DrawnKind::Material, path.to_owned(), None);
        parts.material = Some(path.to_owned());
    }
    lights.extend(things.of_name.into_values());
    lights
}

pub(super) fn scene_without<'a>(
    scene: &RenderScene,
    things: impl Iterator<Item = &'a DrawnThing>,
) -> RenderScene {
    let mut gone = Parts::default();
    let mut materials = BTreeSet::new();
    for thing in things {
        gone.objects.extend(&thing.parts.objects);
        gone.lights.extend(&thing.parts.lights);
        gone.far_lights |= thing.parts.far_lights;
        gone.effect_keys.extend(&thing.parts.effect_keys);
        materials.extend(thing.parts.material.clone());
    }

    let mut scene = scene.clone();
    let mut lights = Vec::new();
    let mut new_places = Vec::new();
    for (index, light) in scene.local_lights.drain(..).enumerate() {
        let is_of_gone_effect = light
            .effect_key
            .is_some_and(|key| gone.effect_keys.contains(&key));
        let stays = !gone.lights.contains(&index) && !is_of_gone_effect;
        new_places.push(stays.then_some(lights.len() as u32));
        lights.extend(stays.then_some(light));
    }
    scene.local_lights = lights;
    if gone.far_lights {
        scene.far_lights.clear();
    }

    let objects = std::mem::take(&mut scene.objects).into_iter().enumerate();
    let objects = objects.filter(|(index, _)| !gone.objects.contains(index));
    scene.objects = objects.map(|(_, object)| object).collect();
    for object in &mut scene.objects {
        let light = object.source_of_light;
        object.source_of_light = light.and_then(|light| new_places[light as usize]);
    }

    let emitters = std::mem::take(&mut scene.particle_emitters).into_iter();
    let (emitters, staying) =
        emitters.partition(|emitter| gone.effect_keys.contains(&emitter.effect_key));
    scene.particle_emitters = staying;
    scene.left_out = Some(LeftOut {
        emitters,
        materials,
    });
    scene
}
