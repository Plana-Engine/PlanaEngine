//! In which order what one can see through is drawn.

/// The GPU sorts the particles of all runs at once and has this many numbers for the runs.
const MOST_PARTICLE_RUNS: usize = 4095;

/// A place in the list of transparent surfaces or in the scene's emitters.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Transparent {
    Surface(usize),
    Emitter(usize),
}

#[derive(Clone, Copy, Debug)]
pub struct TransparentItem {
    pub what: Transparent,
    /// Higher ones lie over lower ones, wherever they are.
    pub sort_priority: i32,
    pub distance_squared: f32,
}

/// What is drawn without anything of the other kind in between.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum TransparentRun {
    /// From far to near.
    Surfaces(Vec<usize>),
    /// The GPU sorts their particles.
    Emitters(Vec<usize>),
}

/// Items that are equally far keep their order, with surfaces before emitters.
pub fn transparent_runs(mut items: Vec<TransparentItem>) -> Vec<TransparentRun> {
    let distance = |item: &TransparentItem| {
        if item.distance_squared.is_finite() {
            item.distance_squared
        } else {
            0.0
        }
    };
    let is_emitter = |item: &TransparentItem| matches!(item.what, Transparent::Emitter(_));
    items.sort_by(|a, b| {
        (a.sort_priority.cmp(&b.sort_priority))
            .then(distance(b).total_cmp(&distance(a)))
            .then(is_emitter(a).cmp(&is_emitter(b)))
    });
    let is_same_run = |a: &TransparentItem, b: &TransparentItem| {
        is_emitter(a) == is_emitter(b) && (!is_emitter(a) || a.sort_priority == b.sort_priority)
    };
    let runs: Vec<_> = items.chunk_by(is_same_run).map(run_of).collect();
    let is_particles = |run: &&TransparentRun| matches!(run, TransparentRun::Emitters(_));
    if runs.iter().filter(is_particles).count() <= MOST_PARTICLE_RUNS {
        return runs;
    }
    let (emitters, surfaces): (Vec<_>, Vec<_>) = items.into_iter().partition(is_emitter);
    [surfaces, emitters]
        .iter()
        .map(|items| run_of(items))
        .collect()
}

/// Of items of one kind.
fn run_of(items: &[TransparentItem]) -> TransparentRun {
    let places = items.iter().map(|item| match item.what {
        Transparent::Surface(place) | Transparent::Emitter(place) => place,
    });
    match items.first().map(|item| item.what) {
        Some(Transparent::Emitter(_)) => TransparentRun::Emitters(places.collect()),
        _ => TransparentRun::Surfaces(places.collect()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn surface(place: usize, distance_m: f32) -> TransparentItem {
        TransparentItem {
            what: Transparent::Surface(place),
            sort_priority: 0,
            distance_squared: distance_m * distance_m,
        }
    }

    fn emitter(place: usize, distance_m: f32, sort_priority: i32) -> TransparentItem {
        TransparentItem {
            what: Transparent::Emitter(place),
            sort_priority,
            distance_squared: distance_m * distance_m,
        }
    }

    #[test]
    fn emitters_are_drawn_between_surfaces_by_distance() {
        let runs = transparent_runs(vec![
            emitter(0, 2.0, 0),
            surface(0, 5.0),
            emitter(1, 8.0, 0),
            emitter(2, 7.0, 0),
        ]);
        let expected = [
            TransparentRun::Emitters(vec![1, 2]),
            TransparentRun::Surfaces(vec![0]),
            TransparentRun::Emitters(vec![0]),
        ];
        assert_eq!(runs, expected);
    }

    #[test]
    fn a_higher_priority_lies_over_what_is_nearer() {
        let runs = transparent_runs(vec![
            surface(0, 1.0),
            surface(1, 3.0),
            emitter(0, 9.0, 1),
            emitter(1, 4.0, 0),
        ]);
        let expected = [
            TransparentRun::Emitters(vec![1]),
            TransparentRun::Surfaces(vec![1, 0]),
            TransparentRun::Emitters(vec![0]),
        ];
        assert_eq!(runs, expected);
        let runs = transparent_runs(vec![emitter(0, 9.0, 1), emitter(1, 4.0, 0)]);
        let expected = [vec![1], vec![0]].map(TransparentRun::Emitters);
        assert_eq!(runs, expected);
    }

    #[test]
    fn too_many_runs_become_one_of_each_kind() {
        let count = MOST_PARTICLE_RUNS + 1;
        let items = (0..count).flat_map(|place| {
            let distance_m = 10.0 + 2.0 * place as f32;
            [
                emitter(place, distance_m, 0),
                surface(place, distance_m + 1.0),
            ]
        });
        let runs = transparent_runs(items.collect());
        let from_far = || (0..count).rev().collect();
        let expected = [
            TransparentRun::Surfaces(from_far()),
            TransparentRun::Emitters(from_far()),
        ];
        assert_eq!(runs, expected);
    }
}
