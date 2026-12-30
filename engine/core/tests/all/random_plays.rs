use std::panic::catch_unwind;

use plana_core::random::RandomStream;
use plana_core::random_plays::check_random_plays;

fn some_numbers(random: &mut RandomStream) -> Vec<i32> {
    (0..40).map(|_| random.next_i32_in(0, 9)).collect()
}

#[test]
fn a_play_that_goes_wrong_is_reported_with_only_the_steps_that_matter() {
    let panic = catch_unwind(|| {
        check_random_plays(20, some_numbers, |steps| {
            let seven = steps.iter().position(|&step| step == 7);
            let three_after = seven.is_some_and(|seven| steps[seven..].contains(&3));
            assert!(!three_after, "a 3 came after a 7");
        });
    });
    let message = *panic.unwrap_err().downcast::<String>().unwrap();
    assert!(message.starts_with("a 3 came after a 7"), "{message}");
    assert!(message.contains("[\n    7,\n    3,\n]"), "{message}");
    assert!(message.contains("PLANA_RANDOM_SEED="), "{message}");
}
