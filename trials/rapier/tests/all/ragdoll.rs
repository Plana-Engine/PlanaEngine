use rapier_trial::parallel::map_worlds;
use rapier_trial::quality::{Faults, quantile};
use rapier_trial::ragdoll::{RagdollSettings, WorldSettings, simulate_fall};
use rapier_trial::starts::falls;

#[test]
fn joints_hold_through_every_kind_of_fall() {
    let world = WorldSettings { internal_iterations: 2, ..WorldSettings::default() };
    let falls = falls(48);
    let faults = map_worlds(&falls, |fall| {
        let poses = simulate_fall(fall, world, RagdollSettings::recommended());
        Faults::of(fall, &poses)
    });
    let faults = Faults::all(faults);
    let gap_mm = [quantile(&faults.joint_gap_mm, 0.99), quantile(&faults.joint_gap_mm, 1.0)];
    assert!(gap_mm[0] < 1.0 && gap_mm[1] < 30.0, "joints came apart by {gap_mm:?} mm");
    let bent_deg = [quantile(&faults.bent_too_far_deg, 0.99), quantile(&faults.bent_too_far_deg, 1.0)];
    assert!(bent_deg[0] < 1.0 && bent_deg[1] < 25.0, "limbs bent {bent_deg:?} degrees too far");
    assert!(quantile(&faults.in_ground_mm, 0.99) < 10.0);
    assert!(quantile(&faults.settle_sec, 1.0) < 8.0, "a body never came to rest");
}
