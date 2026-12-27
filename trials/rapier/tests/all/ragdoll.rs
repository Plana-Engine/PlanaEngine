use rapier_trial::parallel::map_worlds;
use rapier_trial::quality::{Faults, quantile};
use rapier_trial::ragdoll::{add_ragdoll, add_static_boxes, new_world, simulate_fall};
use rapier_trial::rapier::prelude::*;
use rapier_trial::starts::{TICKS_PER_SEC, falls};

#[test]
fn joints_hold_through_every_kind_of_fall() {
    let falls = falls(48);
    let faults = map_worlds(&falls, |fall| {
        let poses = simulate_fall(fall);
        Faults::of(fall, &poses)
    });
    let faults = Faults::all(faults);
    let gap_mm = [quantile(&faults.joint_gap_mm, 0.99), quantile(&faults.joint_gap_mm, 1.0)];
    assert!(gap_mm[0] < 5.0 && gap_mm[1] < 150.0, "joints came apart by {gap_mm:?} mm");
    assert!(quantile(&faults.in_ground_mm, 0.99) < 10.0);
    assert!(quantile(&faults.settle_sec, 1.0) < 8.0, "a body never came to rest");
}

#[test]
fn a_ragdoll_falls_asleep() {
    for fall in falls(16) {
        let mut world = new_world();
        add_static_boxes(&mut world, &fall, Vector::ZERO);
        let ragdoll = add_ragdoll(&mut world, &fall, Vector::ZERO);
        for _ in 0..30 * TICKS_PER_SEC {
            world.step();
        }
        assert!(ragdoll.iter().all(|limb| world.bodies[*limb].is_sleeping()), "{} is still awake", fall.name);
    }
}
