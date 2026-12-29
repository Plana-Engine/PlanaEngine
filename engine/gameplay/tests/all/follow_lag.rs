use log::Level;
use plana_core::logging::capture;
use plana_core::math::{Vec3, quat_from_pitch_yaw_roll_deg};
use plana_world::components::{ChildOf, FollowLag, FollowLagRuntime, GlobalTransform};
use plana_world::entity::EntityId;

use crate::{LookingGame, Session};

const BESIDE_M: f64 = 0.5;
const SPEED_MPS: f64 = 3.0;

struct Chase {
    session: Session,
    hero: EntityId,
    drone: EntityId,
}

impl Chase {
    /// Beside a hero that has run for two seconds.
    fn trailing() -> Self {
        let mut session = Session::new(&LookingGame);
        let hero = session.spawn_at("Hero", 0.0, 0.0, 0.0);
        let drone = session.spawn_at("Drone", BESIDE_M, 2.0, 0.0);
        let parent = session.world.entities().make_ref(hero);
        session.world.insert(
            drone,
            ChildOf {
                parent: Some(parent),
            },
        );
        session.world.insert(drone, FollowLag::default());
        let mut run = Self {
            session,
            hero,
            drone,
        };
        run.session.tick();
        assert!(run.behind_m().abs() < 1e-6);
        let mut before_x = run.global(run.drone).position.x;
        for _ in 0..120 {
            run.move_hero(SPEED_MPS / 60.0, false);
            let x = run.global(run.drone).position.x;
            assert!(x > before_x);
            before_x = x;
        }
        assert!((run.behind_m() - SPEED_MPS / 10.0).abs() < 0.03);
        assert!((run.global(run.drone).position.y - 2.0).abs() < 1e-6);
        run
    }
    fn global(&self, entity: EntityId) -> &GlobalTransform {
        self.session.world.expect(entity)
    }
    fn behind_m(&self) -> f64 {
        self.global(self.hero).position.x + BESIDE_M - self.global(self.drone).position.x
    }
    fn move_hero(&mut self, x: f64, teleported: bool) {
        self.session.edit_place(self.hero, |place| {
            place.position.x += x;
            if teleported {
                place.mark_teleported();
            }
        });
        self.session.tick();
    }
}

#[test]
fn a_child_with_a_lag_comes_to_rest_at_its_place() {
    let mut run = Chase::trailing();
    run.session.ticks(120);
    assert!(run.behind_m().abs() < 1e-6);
}

#[test]
fn a_teleport_and_a_new_parent_take_it_along_at_once() {
    let mut run = Chase::trailing();
    run.move_hero(100.0, true);
    assert!(run.behind_m().abs() < 1e-6);

    let mut run = Chase::trailing();
    let other = run.session.spawn_at("OtherHero", 50.0, 0.0, 0.0);
    let parent = run.session.world.entities().make_ref(other);
    run.session.world.insert(
        run.drone,
        ChildOf {
            parent: Some(parent),
        },
    );
    run.session.tick();
    assert!((run.global(run.drone).position.x - 50.0 - BESIDE_M).abs() < 1e-6);
}

#[test]
fn a_turning_parent_swings_it_around_softly() {
    let mut run = Chase::trailing();
    run.session.ticks(120);
    run.session.edit_place(run.hero, |place| {
        place.rotation = quat_from_pitch_yaw_roll_deg(Vec3::new(0.0, 90.0, 0.0));
    });
    run.session.tick();
    assert!(run.behind_m() < 0.5 * BESIDE_M);
    run.session.ticks(120);
    assert!((run.behind_m() - BESIDE_M).abs() < 1e-6);
}

#[test]
fn a_lag_that_follows_nothing_is_reported_once() {
    let mut session = Session::new(&LookingGame);
    let alone = session.spawn_at("Alone", 0.0, 0.0, 0.0);
    session.world.insert(alone, FollowLag::default());
    let ((), lines) = capture(|| session.ticks(3));
    let warned = |(level, text): &&(Level, String)| {
        *level == Level::Warn && text.contains("FollowLag does nothing")
    };
    assert_eq!(lines.iter().filter(warned).count(), 1);
    assert!(
        session
            .world
            .expect::<FollowLagRuntime>(alone)
            .follows_nothing
    );

    let parent = session.spawn_at("Parent", 0.0, 0.0, 0.0);
    let parent = session.world.entities().make_ref(parent);
    session.world.insert(
        alone,
        ChildOf {
            parent: Some(parent),
        },
    );
    session.tick();
    assert!(
        !session
            .world
            .expect::<FollowLagRuntime>(alone)
            .follows_nothing
    );
}
