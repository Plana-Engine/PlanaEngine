use rapier_trial::parallel::on_threads;
use rapier_trial::replay::{Crowd, crowd};

const TICKS: usize = 180;

fn run(crowd: &mut Crowd, ticks: usize) -> u64 {
    (0..ticks).for_each(|_| crowd.step());
    crowd.fingerprint()
}

/// The numbers were taken on Linux.
#[test]
fn a_replay_is_equal_with_any_number_of_threads_and_on_any_system() {
    let expected = if size_of::<rapier_trial::rapier::prelude::Real>() == 8 {
        0x56A2_C88D_2B75_C8BA
    } else {
        0x236C_D0DC_0033_BAA7
    };
    for threads in [1, 2, 4] {
        let fingerprint = on_threads(threads, || run(&mut crowd(400, 12, 2), TICKS));
        assert_eq!(fingerprint, expected, "{fingerprint:#X} with {threads} threads");
    }
}

#[test]
fn a_stored_world_goes_on_as_if_never_stored() {
    let mut straight = crowd(400, 12, 2);
    run(&mut straight, TICKS / 2);
    let stored = bincode::serialize(&straight.world).unwrap();
    let mut restored = Crowd { world: bincode::deserialize(&stored).unwrap(), ragdolls: straight.ragdolls.clone() };
    assert_eq!(run(&mut straight, TICKS / 2), run(&mut restored, TICKS / 2));
    println!("{} bytes", stored.len());
}
