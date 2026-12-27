use rapier_trial::parallel::on_threads;
use rapier_trial::rapier::prelude::PhysicsWorld;
use rapier_trial::replay::{crowd, fingerprint};

const TICKS: usize = 180;

fn run(world: &mut PhysicsWorld, ticks: usize) -> u64 {
    (0..ticks).for_each(|_| world.step());
    fingerprint(world)
}

/// The number was taken on Linux.
#[test]
fn a_replay_is_equal_with_any_number_of_threads_and_on_any_system() {
    for threads in [1, 2, 4] {
        let replayed = on_threads(threads, || run(&mut crowd(400, 12), TICKS));
        assert_eq!(replayed, 0x46BF_EDD4_0677_5BF1, "{replayed:#X} with {threads} threads");
    }
}

#[test]
fn a_stored_world_goes_on_as_if_never_stored() {
    let mut straight = crowd(400, 12);
    run(&mut straight, TICKS / 2);
    let stored = bincode::serialize(&straight).unwrap();
    let mut restored: PhysicsWorld = bincode::deserialize(&stored).unwrap();
    assert_eq!(run(&mut straight, TICKS / 2), run(&mut restored, TICKS / 2));
}
