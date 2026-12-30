//! Lets feet and bodies leave marks in snow and mud, push plants aside and kick up what lies there.

use plana_anim::shown_pose::ShownPoses;
use plana_asset::humanoid::BoneId;
use plana_core::asset_path::PrefabPath;
use plana_core::math::{Mat4, Vec3, WorldPosition};
use plana_physics::components::PHYSICS_WRITE;
use plana_physics::ground_cover::GroundCover;
use plana_physics::ground_marks::{FootPose, GroundMarks, GroundUnder, Grounds, Mover, PlantPush};
use plana_physics::movers::{Movers, MovingBody};
use plana_world::components::{GlobalTransform, SoundPlayRequest};
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut, Sender};
use plana_world::world::{Commands, Entities};

const SNOW_KICK: &str = "engine://prefabs/ground/snow_kick.prefab.json";
const MUD_SPLATTER: &str = "engine://prefabs/ground/mud_splatter.prefab.json";
/// Of one tick; a crowd does not need more.
const MOST_KICKS: usize = 8;

pub fn add_ground_mark_systems(systems: &mut Scheduler) {
    systems.add_with(&PHYSICS_WRITE, SystemStage::Animation, leave_ground_marks);
}

/// Something came down on soft ground.
struct Kick {
    at: WorldPosition,
    prefab: &'static str,
}

impl Kick {
    /// None where nothing flies up.
    fn of(ground: &GroundUnder, at: WorldPosition, speed_mps: f32) -> Option<Self> {
        const LEAST_SPEED_MPS: f32 = 1.0;
        const LEAST_SNOW_M: f32 = 0.02;
        const LEAST_MUD_M: f32 = 0.02;
        const LEAST_WETNESS: f32 = 0.4;
        if speed_mps < LEAST_SPEED_MPS {
            return None;
        }
        if ground.snow_depth_m > LEAST_SNOW_M {
            let at = at.translated(Vec3::Y * ground.snow_depth_m);
            return Some(Self {
                at,
                prefab: SNOW_KICK,
            });
        }
        let is_muddy = ground.mud_depth_m > LEAST_MUD_M && ground.wetness > LEAST_WETNESS;
        is_muddy.then_some(Self {
            at,
            prefab: MUD_SPLATTER,
        })
    }
}

/// None on most ways, as one rustle lasts longer than a way.
fn rustle_volume_db(way: &PlantPush) -> Option<f32> {
    const WAYS_PER_RUSTLE: u32 = 3;
    const LEAST_SPEED_MPS: f32 = 0.4;
    const FULL_SPEED_MPS: f32 = 4.0;
    let speed_mps = way.velocity_mps.length();
    let is_heard = way.ways_before % WAYS_PER_RUSTLE == 1 && speed_mps > LEAST_SPEED_MPS;
    is_heard.then(|| 20.0 * (speed_mps / FULL_SPEED_MPS).min(1.0).log10())
}

/// Left and right; none without a humanoid pose.
fn feet_of(
    body: &MovingBody,
    place: &GlobalTransform,
    poses: &ShownPoses,
) -> Option<[FootPose; 2]> {
    const REFERENCE_HEIGHT_M: f32 = 1.72;
    const FOOT_LENGTH_M: f32 = 0.14;
    let avatar = poses.avatar(body.entity)?;
    let pose = poses.model_matrices(body.entity);
    let joint = |bone: BoneId| -> Option<&Mat4> { pose.get(avatar.joint_index(bone)? as usize) };
    let foot = |is_left: bool, ankle: BoneId, toes: BoneId| {
        let ankle = joint(ankle)?.w_axis.truncate();
        let scale = avatar.total_height_m * place.scale.y.abs() / REFERENCE_HEIGHT_M;
        let toes = joint(toes).map_or_else(
            || ankle + Vec3::new(0.0, -0.065, -FOOT_LENGTH_M),
            |toes| toes.w_axis.truncate(),
        );
        Some(FootPose {
            is_left,
            ankle: place.transform_point3(ankle),
            toes: place.transform_point3(toes),
            scale,
        })
    };
    Some([
        foot(true, BoneId::LeftFoot, BoneId::LeftToes)?,
        foot(false, BoneId::RightFoot, BoneId::RightToes)?,
    ])
}

pub fn leave_ground_marks(
    time: Res<FixedTime>,
    movers: Movers,
    grounds: Grounds,
    poses: ShownPoses,
    places: Query<&GlobalTransform>,
    plants: Query<&GroundCover>,
    mut marks: ResMut<GroundMarks>,
    entities: &Entities,
    mut sounds: Sender<SoundPlayRequest>,
    commands: Commands,
) {
    if time.delta_sec <= 0.0 {
        return;
    }
    let marks = &mut *marks;
    let tick = time.tick;
    marks.forget_old(tick);
    marks.shed_coatings(time.delta_sec);
    let has_plants = plants.iter().next().is_some();
    let can_be_soft = grounds.can_be_soft();
    if !has_plants && !can_be_soft {
        return;
    }
    let mut kicks = Vec::new();
    for body in movers.find() {
        const REACH_M: f32 = 1.0;
        let mover = Mover {
            entity: body.entity,
            part: body.part,
        };
        let bottom = body.bottom();
        if has_plants {
            let new_way = marks.push_plants(PlantPush {
                mover,
                from: bottom,
                to: bottom,
                velocity_mps: body.velocity_mps,
                half_width_m: body.half_width_m,
                height_m: 2.0 * body.half_height_m,
                tick,
                ways_before: 0,
            });
            if let Some(way) = new_way
                && let Some(volume_db) = rustle_volume_db(way)
                && let Some(plants) = grounds.plants_at(bottom)
                && let Some(cue) = &plants.brush_cue
            {
                sounds.send(SoundPlayRequest {
                    cue: cue.clone(),
                    emitter: Some(entities.make_ref(body.entity)),
                    volume_db,
                });
            }
        }
        if !can_be_soft {
            continue;
        }
        let ignore = [body.entity];
        let below = |from: WorldPosition| {
            let from = from.translated(Vec3::Y * 0.5 * REACH_M);
            grounds.below(from, REACH_M, &ignore)
        };
        let speed_mps = body.velocity_mps.length();
        let feet = places.get(body.entity).filter(|_| body.is_walker);
        if let Some(feet) = feet.and_then(|place| feet_of(&body, place, &poses)) {
            for (part, foot) in (0..).zip(&feet) {
                let Some(ground) = below(foot.ankle) else {
                    continue;
                };
                let mover = Mover { part, ..mover };
                if marks.follow_foot(mover, foot, &ground, &time) {
                    marks.coat(body.entity, &ground);
                    let at = WorldPosition::new(foot.toes.x, ground.position.y, foot.toes.z);
                    kicks.extend(Kick::of(&ground, at, speed_mps));
                }
            }
            continue;
        }
        let Some(ground) = below(bottom) else {
            continue;
        };
        let lifted_m = (bottom.y - ground.position.y) as f32;
        let has_put_down = if body.is_walker {
            const ON_GROUND_M: f32 = 0.1;
            (lifted_m < ON_GROUND_M)
                .then(|| marks.follow_unseen_feet(mover, &ground, body.velocity_mps, tick))
                .flatten()
        } else {
            let is_new = marks.press(mover, &ground, body.half_width_m, lifted_m, tick);
            is_new.then_some(ground.position)
        };
        kicks.extend(has_put_down.and_then(|at| Kick::of(&ground, at, speed_mps)));
    }
    for kick in kicks.into_iter().take(MOST_KICKS) {
        commands.spawn_prefab(
            &PrefabPath::from_text(kick.prefab),
            SpawnOptions::at(kick.at),
        );
    }
}
