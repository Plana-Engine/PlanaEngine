//! The systems' part of breaking: what the components say into the simulation, and what broke back.

use log::warn;
use plana_core::asset_path::MeshPath;
use plana_core::background;
use plana_core::math::Vec3;
use plana_world::SystemParam;
use plana_world::components::{Mesh, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::{MessageWriter, Steering, Taker};
use std::collections::BTreeSet;
use std::sync::Arc;

use crate::bodies::{Simulation, WantedBody};
use crate::breakable::{BreakRequest, BreakableRuntime, BrokenMessage};
use crate::breaking::{BreakHit, Loosened};
use crate::components::PhysicsKey;
use crate::physics_world::PhysicsWorld;
use crate::pieces::{Pieces, PreparedPieces, size_and_stretch};
use crate::tag::Tag;

/// What the components say of one entity that breaks.
pub(crate) struct BreakableParts<'a> {
    pub entity: EntityId,
    pub mesh: Option<&'a MeshPath>,
    pub runtime: &'a BreakableRuntime,
    pub transform: &'a Transform,
    pub tag: Tag,
    pub wanted: WantedBody,
}

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
pub struct Breaks<'w> {
    requests: Taker<'w, BreakRequest>,
    steering: Steering<'w>,
    meshes: Query<'w, &'static Mesh>,
    runtimes: Query<'w, &'static mut BreakableRuntime>,
    broken: MessageWriter<'w, BrokenMessage>,
}

impl PhysicsWorld {
    fn find_pieces(&self, mesh: &MeshPath, scale: Vec3) -> Arc<PreparedPieces> {
        let (_, stretch) = size_and_stretch(scale);
        self.piece_library.find(mesh.as_str(), stretch, ())
    }

    /// Makes the pieces in the background, so that the tick of the first hit finds them ready.
    pub(crate) fn prepare_to_break(&mut self, entity: EntityId, mesh: &Mesh, scale: Vec3) {
        let (Some(mesh), Some(assets)) = (&mesh.mesh_asset_path, self.assets.clone()) else {
            return;
        };
        let pieces = self.find_pieces(mesh, scale);
        let is_new = Arc::strong_count(&pieces) == 1;
        let Some(body) = self.simulation.bodies.get_mut(&entity).map(Arc::make_mut) else {
            return;
        };
        body.pieces = Some(pieces.clone());
        if is_new {
            background::spawn("physics.make_pieces", move || {
                pieces.make(&assets);
            });
        }
    }

    fn pieces_of(&mut self, mesh: Option<&MeshPath>, scale: Vec3) -> Option<Arc<Pieces>> {
        let path = mesh?.as_str();
        let prepared = self.find_pieces(mesh?, scale);
        let pieces = prepared.make(self.assets.as_ref()?).cloned();
        if pieces.is_none() && self.warned_meshes.insert(path.to_owned()) {
            warn!(
                "'{path}' cannot break: give its cook sidecar a fracture, such as {{\"fracture\": {{\"material\": \
                 \"Stone\"}}}}"
            );
        }
        pieces
    }

    /// Those that nothing asks for any more are whole again.
    pub(crate) fn keep_broken(&mut self, still: &BTreeSet<EntityId>) {
        let broken = self.simulation.breaking.broken.keys().copied();
        let stale: Vec<EntityId> = broken.filter(|entity| !still.contains(entity)).collect();
        for entity in stale {
            self.simulation.stop_breaking(entity);
        }
    }

    /// Makes the pieces that the runtime names loose: another machine, a save or a rewind may have written it.
    pub(crate) fn follow_breakable(&mut self, parts: BreakableParts) -> Option<Loosened> {
        let BreakableParts {
            entity,
            mesh,
            runtime,
            transform,
            tag,
            wanted,
        } = parts;
        let loose = &runtime.loose_pieces;
        let known = self.simulation.breaking.broken.get(&entity);
        if known.is_some_and(|broken| broken.stands_at(transform) && broken.has_lost(loose)) {
            return None;
        }
        let goes_on =
            known.is_some_and(|broken| broken.stands_at(transform) && broken.can_lose(loose));
        // What was broken before it came here has no pieces left that fall.
        let is_seen = goes_on || known.is_none() && self.simulation.bodies.contains_key(&entity);
        if !goes_on {
            let pieces = self.pieces_of(mesh, transform.scale)?;
            let place = Transform {
                rotation: transform.rotation.normalize(),
                ..transform.clone()
            };
            self.simulation
                .start_breaking(entity, pieces, (tag, wanted), &place);
        }
        let hit = is_seen.then_some(BreakHit {
            position: runtime.last_hit_position,
            radius_m: runtime.last_hit_radius_m,
            impulse_ns: runtime.last_hit_impulse_ns,
        });
        self.simulation
            .follow_loose(entity, loose, hit.as_ref(), &self.layers)
    }

    /// Carries out the hits, as many as a tick can take.
    pub(crate) fn break_things(&mut self, entities: &Entities, breaks: &mut Breaks) {
        for request in breaks.requests.take() {
            let Some(entity) = entities.resolve(&request.target) else {
                continue;
            };
            let hit = BreakHit {
                position: request.position,
                radius_m: request.radius_m,
                impulse_ns: request.impulse_ns,
            };
            if !breaks.runtimes.contains(entity) || !hit.is_finite() {
                warn!("BreakRequest: entity {entity:?} has no Breakable, or the hit is not finite");
            } else if !breaks.steering.is_elsewhere(entity) {
                self.simulation.breaking.waiting.push_back((entity, hit));
            }
        }
        let before = self.simulation.falling_count();
        let mut loosened = Vec::new();
        while self.has_room(before)
            && let Some((entity, hit)) = self.simulation.breaking.landings.pop_front()
        {
            loosened.extend(self.simulation.hit_parts(entity, &hit, &self.layers));
        }
        while self.has_room(before)
            && let Some((entity, hit)) = self.simulation.breaking.waiting.pop_front()
        {
            let Some(runtime) = breaks.runtimes.get_mut(entity) else {
                continue;
            };
            if !self.simulation.breaking.broken.contains_key(&entity) {
                let Some(body) = self.simulation.bodies.get(&entity) else {
                    continue;
                };
                let tag = Tag {
                    entity,
                    surface: Tag::of(&self.simulation.rapier.colliders[body.collider]).surface,
                };
                let (wanted, place) = (body.wanted.clone(), body.place());
                let mesh = breaks
                    .meshes
                    .get(entity)
                    .and_then(|mesh| mesh.mesh_asset_path.as_ref());
                let Some(pieces) = self.pieces_of(mesh, place.scale) else {
                    continue;
                };
                self.simulation
                    .start_breaking(entity, pieces, (tag, wanted), &place);
            }
            loosened.extend(self.simulation.hit_parts(entity, &hit, &self.layers));
            let Some(loose) = self.simulation.pieces_loose_after(entity, &hit) else {
                continue;
            };
            if loose != runtime.loose_pieces {
                runtime.loose_pieces = loose;
                runtime.last_hit_position = hit.position;
                runtime.last_hit_radius_m = hit.radius_m;
                runtime.last_hit_impulse_ns = hit.impulse_ns;
                let loose = &runtime.loose_pieces;
                loosened.extend(self.simulation.follow_loose(
                    entity,
                    loose,
                    Some(&hit),
                    &self.layers,
                ));
            }
        }
        for loosened in loosened {
            self.announce(loosened, entities, &mut breaks.broken);
        }
    }

    fn has_room(&self, before: usize) -> bool {
        let made = self.simulation.falling_count().saturating_sub(before);
        Simulation::has_room_for_pieces(made)
    }

    pub(crate) fn announce(
        &self,
        loosened: Loosened,
        entities: &Entities,
        messages: &mut MessageWriter<BrokenMessage>,
    ) {
        let Some(broken) = self.simulation.breaking.broken.get(&loosened.entity) else {
            return;
        };
        messages.write(BrokenMessage {
            entity: entities.make_ref(loosened.entity),
            positions: loosened.positions,
            had_fallen: loosened.had_fallen,
            standing_count: broken.standing_count(),
            material: broken.material(),
            dust: broken.dust().clone(),
        });
    }
}
