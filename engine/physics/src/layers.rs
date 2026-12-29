//! Which bodies collide: every body is on one named layer.

use std::collections::{BTreeMap, BTreeSet};
use std::ops::{BitOr, BitOrAssign};
use std::sync::{Arc, Mutex, PoisonError};

use log::{error, warn};
use plana_core::string_id::StringId;
use plana_world::{Reflect, Resource};

pub const DEFAULT_LAYER: &str = "default";
pub const CHARACTER_LAYER: &str = "character";
pub const DEBRIS_LAYER: &str = "debris";
pub const RAGDOLL_LAYER: &str = "ragdoll";
pub const HITBOX_LAYER: &str = "hitbox";
pub const MAX_LAYERS: usize = 32;

/// What bodies on one named physics layer collide with, and whether they are walls and floors
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct PhysicsLayer {
    /// Layers bodies on this layer collide with; naming a pair on either side is enough
    pub collides_with: Vec<StringId>,
    /// Hides from AI sight, muffles sound, stops the camera arm and carries feet
    pub is_wall: bool,
}

/// Named physics collision layers (up to 32) and their symmetric collision matrix
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(tuning = "physics_layers")]
pub struct PhysicsLayersParams {
    /// Named collision layers and the layers each collides with
    #[field(keeps_unnamed_entries, default = engine_layers())]
    pub layers: BTreeMap<StringId, PhysicsLayer>,
}

fn engine_layers() -> BTreeMap<StringId, PhysicsLayer> {
    let layer = |name: &str, collides_with: &[&str]| {
        let layer = PhysicsLayer {
            collides_with: collides_with
                .iter()
                .map(|name| StringId::new(name))
                .collect(),
            is_wall: name == DEFAULT_LAYER,
        };
        (StringId::new(name), layer)
    };
    [
        layer(DEFAULT_LAYER, &[DEFAULT_LAYER]),
        layer(CHARACTER_LAYER, &[]),
        layer(DEBRIS_LAYER, &[DEFAULT_LAYER, DEBRIS_LAYER]),
        layer(RAGDOLL_LAYER, &[DEFAULT_LAYER, RAGDOLL_LAYER]),
        layer(HITBOX_LAYER, &[]),
    ]
    .into()
}

/// A set of layers. `PhysicsWorld::layers` makes one from names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct LayerMask(pub(crate) u32);

impl LayerMask {
    pub const ALL: Self = Self(u32::MAX);
    pub const NONE: Self = Self(0);

    pub fn is_empty(self) -> bool {
        self.0 == 0
    }
    pub(crate) fn of(index: u8) -> Self {
        Self(1 << index)
    }
    pub fn overlaps(self, other: Self) -> bool {
        self.0 & other.0 != 0
    }
}
impl Default for LayerMask {
    fn default() -> Self {
        Self::ALL
    }
}
impl BitOr for LayerMask {
    type Output = Self;
    fn bitor(self, other: Self) -> Self {
        Self(self.0 | other.0)
    }
}
impl BitOrAssign for LayerMask {
    fn bitor_assign(&mut self, other: Self) {
        self.0 |= other.0;
    }
}

/// The layers by number, in which the engine's own come first.
#[derive(Clone, Debug)]
pub(crate) struct Layers {
    names: Vec<StringId>,
    collisions: Vec<LayerMask>,
    pub walls: LayerMask,
    /// What a sensor reports that names no layers.
    pub seen_by_sensors: LayerMask,
    warned_unknown: Arc<Mutex<BTreeSet<StringId>>>,
}

impl Layers {
    pub const DEFAULT: u8 = 0;
    pub const CHARACTER: u8 = 1;
    pub const DEBRIS: u8 = 2;

    pub fn new(params: &PhysicsLayersParams) -> Self {
        let engine = [
            DEFAULT_LAYER,
            CHARACTER_LAYER,
            DEBRIS_LAYER,
            RAGDOLL_LAYER,
            HITBOX_LAYER,
        ];
        let mut names = engine.map(StringId::new).to_vec();
        let mut own: Vec<_> = params
            .layers
            .keys()
            .copied()
            .filter(|name| !name.is_empty() && !names.contains(name))
            .collect();
        own.sort_unstable_by_key(|name| name.text());
        names.append(&mut own);
        for left_out in names.iter().skip(MAX_LAYERS) {
            error!("physics_layers defines more than {MAX_LAYERS} layers; ignoring '{left_out}'");
        }
        names.truncate(MAX_LAYERS);
        let mut layers = Self {
            collisions: vec![LayerMask::NONE; names.len()],
            names,
            // The default layer is wall and floor whatever the project's table says.
            walls: LayerMask::of(Self::DEFAULT),
            seen_by_sensors: LayerMask::NONE,
            warned_unknown: Arc::default(),
        };
        for (&name, layer) in &params.layers {
            let Some(index) = layers.find(name) else {
                continue;
            };
            if layer.is_wall {
                layers.walls |= LayerMask::of(index);
            }
            for &partner in &layer.collides_with {
                if let Some(other) = layers.find(partner) {
                    layers.collisions[usize::from(index)] |= LayerMask::of(other);
                    layers.collisions[usize::from(other)] |= LayerMask::of(index);
                } else {
                    warn!("physics_layers: layer '{name}' collides_with unknown layer '{partner}'");
                }
            }
        }
        for index in 0..layers.names.len() as u8 {
            if index == Self::CHARACTER || !layers.collisions_of(index).is_empty() {
                layers.seen_by_sensors |= LayerMask::of(index);
            }
        }
        layers
    }

    fn find(&self, name: StringId) -> Option<u8> {
        self.names
            .iter()
            .position(|known| *known == name)
            .map(|index| index as u8)
    }
    fn find_or_warn(&self, name: StringId, consequence: &str) -> Option<u8> {
        if name.is_empty() {
            return Some(Self::DEFAULT);
        }
        let found = self.find(name);
        if found.is_none() {
            let mut warned = self
                .warned_unknown
                .lock()
                .unwrap_or_else(PoisonError::into_inner);
            if warned.insert(name) {
                warn!("Unknown physics layer '{name}'{consequence}");
            }
        }
        found
    }

    /// The layer of a body.
    pub fn index_of(&self, name: StringId) -> u8 {
        self.find_or_warn(name, "; falling back to 'default'")
            .unwrap_or(Self::DEFAULT)
    }
    /// The layers a query names.
    pub fn mask_of(&self, names: impl IntoIterator<Item = StringId>) -> LayerMask {
        names
            .into_iter()
            .filter_map(|name| self.find_or_warn(name, " in query mask; ignoring it"))
            .map(LayerMask::of)
            .fold(LayerMask::NONE, BitOr::bitor)
    }
    pub fn name_of(&self, index: u8) -> StringId {
        self.names[usize::from(index)]
    }
    pub fn collisions_of(&self, index: u8) -> LayerMask {
        let collisions = self.collisions.get(usize::from(index));
        collisions.copied().unwrap_or(LayerMask::NONE)
    }
}
