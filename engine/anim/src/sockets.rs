//! Finds the bone of every `BoneSocket`, after the poses of the tick are made.

use plana_core::math::{Mat4, Vec3, extract_rotation};
use plana_core::string_id::StringId;
use plana_world::components::{BoneSocket, BoneSocketRuntime, ChildOf};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::Srv;

use crate::engine::{AnimationEngine, Shared};
use crate::runtime::{AnimationCacheRuntime, BoundSkeleton};
use crate::shown_pose::ShownPoses;

pub(crate) type Sockets<'w> = Query<
    'w,
    (
        EntityId,
        &'static BoneSocket,
        &'static ChildOf,
        &'static mut BoneSocketRuntime,
    ),
>;

pub(crate) fn place_sockets(
    entities: &Entities,
    engine: Srv<AnimationEngine>,
    poses: ShownPoses,
    caches: Query<&AnimationCacheRuntime>,
    mut sockets: Sockets,
) {
    for (entity, socket, child_of, mut run) in &mut sockets {
        let host = entities
            .resolve(&child_of.parent)
            .filter(|&host| host != entity);
        let placed = host.and_then(|host| {
            let bound = caches.get(poses.owner(host))?.bound.as_ref()?;
            let models = poses.model_matrices(host);
            place_socket(bound, models, socket.socket_name, &engine.shared)
        });
        run.set(placed.unwrap_or_default());
    }
}

/// None for a name that the host does not have, and until its pose is made.
fn place_socket(
    host: &BoundSkeleton,
    models: &[Mat4],
    name: StringId,
    shared: &Shared,
) -> Option<BoneSocketRuntime> {
    if models.is_empty() || name.is_empty() {
        return None;
    }
    let avatar = host.avatar.as_ref();
    let of_avatar = avatar.and_then(|avatar| {
        let socket = avatar.socket(name.text())?;
        let from_joint = Mat4::from_scale_rotation_translation(
            Vec3::splat(1.0),
            socket.local_rotation,
            socket.local_offset,
        );
        Some((socket.joint_index?, from_joint, socket.local_scale))
    });
    let (joint, from_joint, scale) = of_avatar.or_else(|| {
        let joint = host.skeleton.find_joint(name.text());
        Some((joint?, Mat4::IDENTITY, Vec3::splat(1.0)))
    })
    .or_else(|| {
        let skeleton = &host.skeleton.logical_path;
        let name = name.text();
        if shared.is_first_report(format!("{skeleton} {name}")) {
            log::warn!(
                "BoneSocket stays at its parent's origin: skeleton '{skeleton}' has no socket or joint '{name}'"
            );
        }
        None
    })?;
    let model = *models.get(joint as usize)? * from_joint;
    Some(BoneSocketRuntime {
        found: true,
        offset_m: model.w_axis.truncate(),
        rotation: extract_rotation(&model).normalize(),
        scale,
    })
}
