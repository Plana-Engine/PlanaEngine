//! Finds the most expensive of many things without measuring each: what a group costs is measured at once, and only the
//! groups that cost something are split.

use plana_core::error::Result;
use plana_rhi::PassTime;

/// The time of one frame, or what it takes longer because of something in it.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct DrawingCost {
    pub gpu_ms: f64,
    /// On the thread that draws.
    pub cpu_ms: f64,
    /// Of the graphics card, in the order they ran.
    pub passes: Vec<PassTime>,
}

pub(super) trait Stopwatch {
    /// How long a frame takes without these things.
    fn time_without(&mut self, left_out: &[usize]) -> Result<DrawingCost>;
    /// 1 when all of its time is used up.
    fn used_time_ratio(&self) -> f64;
}

pub(super) struct Found {
    pub whole: DrawingCost,
    /// Smaller differences are not told from chance.
    pub least: DrawingCost,
    /// Of each kind in all, in the order they were given.
    pub kinds: Vec<DrawingCost>,
    /// The most expensive first.
    pub things: Vec<(usize, DrawingCost)>,
    /// Groups that there was no time left to split.
    pub groups: Vec<(Vec<usize>, DrawingCost)>,
}

/// The rest of the time is for measuring what was found once more.
const SEARCH_TIME_RATIO: f64 = 0.7;

pub(super) fn find_most_expensive(
    stopwatch: &mut dyn Stopwatch,
    kinds: &[Vec<usize>],
    most: usize,
) -> Result<Found> {
    let mut search = Search::start(stopwatch)?;
    let mut groups = Vec::new();
    for things in kinds {
        groups.push((things.clone(), search.measure(things)?));
    }
    let kinds = groups.iter().map(|(_, cost)| cost.clone()).collect();

    let mut things: Vec<(usize, DrawingCost)> = Vec::new();
    while things.len() < most {
        let Some(group) = search.take_most_expensive(&mut groups) else {
            break;
        };
        match *group.0 {
            [thing] => things.push((thing, group.1)),
            _ if search.stopwatch.used_time_ratio() > SEARCH_TIME_RATIO => {
                groups.push(group);
                break;
            }
            _ => {
                let (first, second) = group.0.split_at(group.0.len() / 2);
                for half in [first, second] {
                    groups.push((half.to_vec(), search.measure(half)?));
                }
            }
        }
    }
    let has_enough = things.len() == most;
    groups.retain(|(_, cost)| !has_enough && search.size(cost) > 0.0);
    groups.sort_by(|(_, left), (_, right)| search.size(right).total_cmp(&search.size(left)));

    for (thing, cost) in &mut things {
        if search.stopwatch.used_time_ratio() > 1.0 {
            break;
        }
        *cost = search.measure_again(*thing, cost)?;
    }
    things.retain(|(_, cost)| search.size(cost) > 0.0);
    things.sort_by(|(_, left), (_, right)| search.size(right).total_cmp(&search.size(left)));
    Ok(Found {
        whole: search.whole.clone(),
        least: search.least(),
        kinds,
        things,
        groups,
    })
}

struct Search<'a> {
    stopwatch: &'a mut dyn Stopwatch,
    /// The newest time of the whole frame. It is taken again after every other one, as a graphics card slowly changes
    /// its speed.
    whole: DrawingCost,
    gpu_changes: Vec<f64>,
    cpu_changes: Vec<f64>,
}

impl<'a> Search<'a> {
    fn start(stopwatch: &'a mut dyn Stopwatch) -> Result<Self> {
        const FIRST_CHANGES: usize = 4;
        let whole = stopwatch.time_without(&[])?;
        let mut search = Self {
            stopwatch,
            whole,
            gpu_changes: Vec::new(),
            cpu_changes: Vec::new(),
        };
        for _ in 0..FIRST_CHANGES {
            search.measure_whole()?;
        }
        Ok(search)
    }

    /// Returns the time before.
    fn measure_whole(&mut self) -> Result<DrawingCost> {
        let now = self.stopwatch.time_without(&[])?;
        let before = std::mem::replace(&mut self.whole, now);
        let gpu_change = self.whole.gpu_ms - before.gpu_ms;
        let cpu_change = self.whole.cpu_ms - before.cpu_ms;
        self.gpu_changes.push(gpu_change.abs());
        self.cpu_changes.push(cpu_change.abs());
        Ok(before)
    }

    fn measure(&mut self, things: &[usize]) -> Result<DrawingCost> {
        let without = self.stopwatch.time_without(things)?;
        let before = self.measure_whole()?;
        let ms_of = |cost: &DrawingCost, pass: &str| {
            let time = cost.passes.iter().find(|time| time.pass == pass);
            time.map_or(0.0, |time| time.ms)
        };
        let difference =
            |before: f64, after: f64, without: f64| f64::midpoint(before, after) - without;
        let passes = self.whole.passes.iter().map(|time| PassTime {
            pass: time.pass,
            ms: difference(
                ms_of(&before, time.pass),
                time.ms,
                ms_of(&without, time.pass),
            ),
        });
        Ok(DrawingCost {
            gpu_ms: difference(before.gpu_ms, self.whole.gpu_ms, without.gpu_ms),
            cpu_ms: difference(before.cpu_ms, self.whole.cpu_ms, without.cpu_ms),
            passes: passes.collect(),
        })
    }

    /// The middle one of three.
    fn measure_again(&mut self, thing: usize, first: &DrawingCost) -> Result<DrawingCost> {
        let (second, third) = (self.measure(&[thing])?, self.measure(&[thing])?);
        let mut costs = [first.clone(), second, third];
        costs.sort_by(|left, right| left.gpu_ms.total_cmp(&right.gpu_ms));
        let cpu_ms = median(costs.iter().map(|cost| cost.cpu_ms).collect());
        let [_, middle, _] = costs;
        Ok(DrawingCost { cpu_ms, ..middle })
    }

    fn least(&self) -> DrawingCost {
        const LEAST_MS: f64 = 0.03;
        const TIMES_USUAL_CHANGE: f64 = 3.0;
        let least = |changes: &Vec<f64>| LEAST_MS.max(median(changes.clone()) * TIMES_USUAL_CHANGE);
        DrawingCost {
            gpu_ms: least(&self.gpu_changes),
            cpu_ms: least(&self.cpu_changes),
            passes: Vec::new(),
        }
    }

    /// The graphics card and the processor work side by side, so the larger one counts. 0 when it may be chance.
    fn size(&self, cost: &DrawingCost) -> f64 {
        let least = self.least();
        let told = |ms: f64, least: f64| if ms >= least { ms } else { 0.0 };
        told(cost.gpu_ms, least.gpu_ms).max(told(cost.cpu_ms, least.cpu_ms))
    }

    /// `None` when no group costs anything.
    fn take_most_expensive(
        &self,
        groups: &mut Vec<(Vec<usize>, DrawingCost)>,
    ) -> Option<(Vec<usize>, DrawingCost)> {
        let sizes = groups.iter().map(|(_, cost)| self.size(cost));
        let (index, size) = sizes.enumerate().max_by(|a, b| a.1.total_cmp(&b.1))?;
        (size > 0.0).then(|| groups.swap_remove(index))
    }
}

pub(super) fn median(mut values: Vec<f64>) -> f64 {
    values.sort_by(f64::total_cmp);
    values.get(values.len() / 2).copied().unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Pretended {
        costs_ms: Vec<f64>,
        noise_ms: f64,
        measured: usize,
        most_measured: usize,
    }

    impl Stopwatch for Pretended {
        fn time_without(&mut self, left_out: &[usize]) -> Result<DrawingCost> {
            const NOISE: [f64; 7] = [0.1, -0.7, 0.4, 1.0, -0.2, -1.0, 0.6];
            let rest = (0..self.costs_ms.len()).filter(|thing| !left_out.contains(thing));
            let noise = NOISE[self.measured % NOISE.len()] * self.noise_ms;
            self.measured += 1;
            let ms = 5.0 + rest.map(|thing| self.costs_ms[thing]).sum::<f64>() + noise;
            Ok(DrawingCost {
                gpu_ms: ms,
                cpu_ms: 1.0,
                passes: vec![PassTime {
                    pass: "surfaces",
                    ms,
                }],
            })
        }
        fn used_time_ratio(&self) -> f64 {
            self.measured as f64 / self.most_measured as f64
        }
    }

    fn pretend(costs_ms: Vec<f64>) -> Pretended {
        Pretended {
            costs_ms,
            noise_ms: 0.01,
            measured: 0,
            most_measured: 10_000,
        }
    }

    fn three_among_a_thousand() -> Vec<f64> {
        let mut costs = vec![0.0; 1000];
        (costs[3], costs[501], costs[999]) = (0.4, 1.2, 0.8);
        costs
    }

    fn names(found: &Found) -> Vec<usize> {
        found.things.iter().map(|(thing, _)| *thing).collect()
    }

    #[test]
    fn the_expensive_ones_are_found_in_few_measurements() {
        let mut stopwatch = pretend(three_among_a_thousand());
        let kinds = [(0..500).collect(), (500..1000).collect()];
        let found = find_most_expensive(&mut stopwatch, &kinds, 10).unwrap();
        assert_eq!(names(&found), [501, 999, 3]);
        assert!((found.things[0].1.gpu_ms - 1.2).abs() < 0.05);
        assert!((found.things[0].1.passes[0].ms - 1.2).abs() < 0.05);
        assert!((found.kinds[1].gpu_ms - 2.0).abs() < 0.05);
        assert_eq!(found.groups.len(), 0);
        assert!(stopwatch.measured < 150, "{}", stopwatch.measured);
    }

    #[test]
    fn it_ends_with_as_many_as_were_asked_for() {
        let mut stopwatch = pretend(three_among_a_thousand());
        let kinds = [(0..1000).collect()];
        let found = find_most_expensive(&mut stopwatch, &kinds, 1).unwrap();
        assert_eq!(names(&found), [501]);
        assert_eq!(found.groups.len(), 0);
    }

    #[test]
    fn what_may_be_chance_is_not_told() {
        let mut stopwatch = pretend(vec![0.02, 0.0, 0.0, 2.0]);
        stopwatch.noise_ms = 0.1;
        let kinds = [vec![0, 1, 2, 3]];
        let found = find_most_expensive(&mut stopwatch, &kinds, 10).unwrap();
        assert_eq!(names(&found), [3]);
        assert!(found.least.gpu_ms > 0.1);
    }

    #[test]
    fn groups_that_are_left_when_time_is_up_are_told() {
        let mut stopwatch = pretend(three_among_a_thousand());
        stopwatch.most_measured = 20;
        let kinds = [(0..500).collect(), (500..1000).collect()];
        let found = find_most_expensive(&mut stopwatch, &kinds, 10).unwrap();
        assert_eq!(names(&found).len(), 0);
        assert!(found.groups[0].0.contains(&501));
        assert!(found.groups[0].0.len() < 500);
        assert!(stopwatch.measured < 30);
    }
}
