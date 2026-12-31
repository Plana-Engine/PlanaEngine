//! Runs the systems of each stage in an order that follows from what they read and write.

use std::collections::{BTreeMap, BTreeSet};
use std::time::Instant;

use crate::pool::Open;
use crate::system::{Accessed, ScopeOrder, Stage, System, SystemName, SystemStage, WhilePaused};
use crate::time::FixedTime;
use crate::world::World;
use crate::world::params::SystemFn;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::measuring::Measuring;
use plana_core::random::RandomStream;
use plana_core::reflect::NamedEnum;
use plana_core::{bail, json_object};

fn names_of(accessed: &[Accessed]) -> Vec<&'static str> {
    accessed.iter().map(|data| data.name()).collect()
}

fn texts_of(systems: &[SystemName]) -> Vec<String> {
    systems.iter().map(ToString::to_string).collect()
}

fn in_both(first: &[Accessed], second: &[Accessed]) -> Vec<&'static str> {
    let shared = first.iter().filter(|data| second.contains(data));
    shared.map(|data| data.name()).collect()
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Timing {
    pub run_count: u64,
    /// The others ran while there was no `Measuring`.
    pub timed_runs: u64,
    pub last_ms: f64,
    pub frame_ms: f64,
    pub total_ms: f64,
    pub max_ms: f64,
}

impl Timing {
    pub fn average_ms(&self) -> f64 {
        self.total_ms / self.timed_runs.max(1) as f64
    }
}

struct Entry<S> {
    system: System<S>,
    is_sync_point: bool,
    timing: Timing,
}

/// The first system runs before the second.
struct Edge {
    from: usize,
    to: usize,
    reason: String,
}

/// The systems of each stage, in the order they run.
type StageOrders = Vec<Vec<usize>>;

struct Schedule {
    order: StageOrders,
    edges: Vec<Edge>,
}

/// Two systems of one stage that share data and have no order, first and second as they run now.
struct UnorderedPair {
    first: usize,
    second: usize,
    written_by_both: Vec<&'static str>,
    second_reads: Vec<&'static str>,
    first_reads: Vec<&'static str>,
}

pub struct Scheduler<S: Stage = SystemStage> {
    entries: Vec<Entry<S>>,
    /// `None` until it is built, and after each change of the systems.
    schedule: Option<Schedule>,
    tie_order_seed: Option<u64>,
    /// Of the last `build`.
    build_error: Option<String>,
}

impl<S: Stage> Default for Scheduler<S> {
    fn default() -> Self {
        Self {
            entries: Vec::new(),
            schedule: None,
            tie_order_seed: None,
            build_error: None,
        }
    }
}

fn excludes<S>(first: &System<S>, second: &System<S>) -> bool {
    let (Some((switch, cases)), Some((other, other_cases))) = (&first.only_in, &second.only_in)
    else {
        return false;
    };
    switch == other && !cases.iter().any(|case| other_cases.contains(case))
}

impl<S: Stage> Scheduler<S> {
    /// Adds a function whose parameters say what it reads and writes, or one that takes `&mut World` and declares
    /// nothing. What is wrong with it shows in `build`.
    pub fn add<Params>(&mut self, stage: S, run: impl SystemFn<Open, Params>) -> &mut System<S> {
        self.add_entry(System::new(stage, run), false)
    }

    /// For a system that writes engine state of the module that holds the key.
    pub fn add_with<K, Params>(
        &mut self,
        _key: &K,
        stage: S,
        run: impl SystemFn<K, Params>,
    ) -> &mut System<S> {
        self.add_entry(System::new(stage, run), false)
    }

    /// The commands apply here, not only at the end of the stage.
    pub fn add_sync_point(&mut self, name: &str, stage: S) -> &mut System<S> {
        let system = self
            .add_entry(
                System::new::<Open, _, _>(stage, World::apply_commands),
                true,
            )
            .named(name);
        if stage.rules().on_fixed_tick {
            system.in_pause(WhilePaused::RunsInAnyPause);
        }
        system
    }

    fn add_entry(&mut self, system: System<S>, is_sync_point: bool) -> &mut System<S> {
        self.schedule = None;
        self.entries.push(Entry {
            system,
            is_sync_point,
            timing: Timing::default(),
        });
        let last = self.entries.len() - 1;
        &mut self.entries[last].system
    }

    fn check_systems(&self) -> Result<()> {
        let mut names = BTreeSet::new();
        for Entry {
            system,
            is_sync_point,
            ..
        } in &self.entries
        {
            system.check()?;
            let (name, stage) = (&system.name, system.stage);
            if *is_sync_point && !stage.rules().changes_structure {
                bail!(
                    "sync point '{name}' is in the stage {}, which does not change structure (StageRules)",
                    stage.name()
                );
            }
            if !names.insert(name) {
                return Err(Error::refused(format!(
                    "two systems are named '{name}': tell them apart with .named(...)"
                )));
            }
        }
        Ok(())
    }

    fn index_of(&self, name: &str) -> Option<usize> {
        self.entries
            .iter()
            .position(|entry| *entry.system.name == *name)
    }
    /// The system that `after` and `before` mean. Of a function that was added more than once, the one without a
    /// `named`.
    fn index_of_ordered(&self, name: &SystemName) -> Option<usize> {
        match name {
            SystemName::Text(name) => self.index_of(name),
            SystemName::Function(path) => {
                let added = || {
                    self.systems()
                        .filter(|(_, system)| system.function == *path)
                };
                let own_name = name.to_string();
                let unnamed = added().find(|(_, system)| *system.name == own_name);
                let only = added().next().filter(|_| added().count() == 1);
                unnamed.or(only).map(|(index, _)| index)
            }
        }
    }
    pub fn is_built(&self) -> bool {
        self.schedule.is_some()
    }

    /// Systems without an order between them run in another order for each seed, so that tests find what is missing.
    pub fn set_tie_order_seed(&mut self, seed: Option<u64>) {
        if self.tie_order_seed != seed {
            self.tie_order_seed = seed;
            self.schedule = None;
        }
    }

    pub fn timings(&self) -> impl Iterator<Item = (&System<S>, &Timing)> {
        self.entries
            .iter()
            .map(|entry| (&entry.system, &entry.timing))
    }
    pub fn end_timing_frame(&mut self) {
        self.entries
            .iter_mut()
            .for_each(|entry| entry.timing.frame_ms = 0.0);
    }
    pub fn reset_timing_peaks(&mut self) {
        self.entries
            .iter_mut()
            .for_each(|entry| entry.timing.max_ms = entry.timing.last_ms);
    }

    // Order

    pub fn build(&mut self) -> Result<()> {
        self.schedule = None;
        match self.find_order() {
            Ok(schedule) => {
                self.schedule = Some(schedule);
                self.build_error = None;
                Ok(())
            }
            Err(failure) => {
                self.build_error = Some(failure.message.clone());
                log::error!("System schedule build failed: {failure}");
                Err(failure)
            }
        }
    }

    /// A query for a component that no module registered would find nothing and say nothing.
    pub fn check_components(&self, world: &World) -> Result<()> {
        for (_, system) in self.systems() {
            for accessed in system.access.reads.iter().chain(&system.access.writes) {
                if let Accessed::Component(name) = accessed
                    && world.pool_by_name(name).is_none()
                {
                    bail!(
                        "system '{}' uses the component {name}, which is not registered: register it in register_types",
                        system.name
                    );
                }
            }
        }
        Ok(())
    }

    fn find_order(&self) -> Result<Schedule> {
        self.check_systems()?;
        let mut edges = Vec::new();
        self.add_declared_edges(&mut edges)?;
        self.add_message_edges(&mut edges)?;
        self.add_request_edges(&mut edges)?;
        let by_declaration = self.sort_stages(&edges)?;
        self.add_access_edges(&by_declaration, &mut edges);
        self.add_reset_edges(&mut edges);
        self.add_scope_edges(&mut edges)?;
        let order = self.sort_stages(&edges)?;
        self.check_sharers_are_ordered(&order, &edges)?;
        Ok(Schedule { order, edges })
    }

    fn systems(&self) -> impl Iterator<Item = (usize, &System<S>)> {
        self.entries.iter().map(|entry| &entry.system).enumerate()
    }
    fn system(&self, index: usize) -> &System<S> {
        &self.entries[index].system
    }

    fn add_declared_edges(&self, edges: &mut Vec<Edge>) -> Result<()> {
        for (index, system) in self.systems() {
            let after = system.after.iter().map(|name| (name, true));
            for (name, runs_after) in after.chain(system.before.iter().map(|name| (name, false))) {
                let relation = if runs_after { "after" } else { "before" };
                let Some(other) = self.index_of_ordered(name) else {
                    let hint = match name {
                        SystemName::Text(_) => "",
                        SystemName::Function(_) => {
                            " (a function that is not added, or only under several names: then write one of them)"
                        }
                    };
                    bail!(
                        "system '{}' runs {relation} unknown system '{name}'{hint}",
                        system.name
                    );
                };
                if other == index {
                    bail!("system '{}' cannot run {relation} itself", system.name);
                }
                let (stage, other_stage) = (system.stage, self.system(other).stage);
                if (runs_after && other_stage > stage) || (!runs_after && other_stage < stage) {
                    bail!(
                        "system '{}' ({}) runs {relation} '{name}', which is in the {} stage {}",
                        system.name,
                        stage.name(),
                        if runs_after { "later" } else { "earlier" },
                        other_stage.name()
                    );
                }
                if other_stage == stage {
                    let (from, to) = if runs_after {
                        (other, index)
                    } else {
                        (index, other)
                    };
                    edges.push(Edge {
                        from,
                        to,
                        reason: format!("{relation} in {}", system.name),
                    });
                }
            }
        }
        Ok(())
    }

    fn add_message_edges(&self, edges: &mut Vec<Edge>) -> Result<()> {
        for (to, reader) in self.systems() {
            for message in &reader.access.read_messages {
                for (from, writer) in self.systems() {
                    if from == to || !writer.access.written_messages.contains(message) {
                        continue;
                    }
                    if writer.stage > reader.stage {
                        bail!(
                            "system '{}' ({}) reads {message}, which '{}' writes in the later stage {}: move the \
                             reader to {} or later",
                            reader.name,
                            reader.stage.name(),
                            writer.name,
                            writer.stage.name(),
                            writer.stage.name()
                        );
                    }
                    if writer.stage == reader.stage {
                        edges.push(Edge {
                            from,
                            to,
                            reason: format!("reads {message}"),
                        });
                    }
                }
            }
        }
        Ok(())
    }

    fn add_request_edges(&self, edges: &mut Vec<Edge>) -> Result<()> {
        let mut takers = BTreeMap::new();
        for (index, system) in self.systems() {
            for &request in &system.access.takes {
                if let Some(first) = takers.insert(request, index) {
                    bail!(
                        "request {request} is taken by both '{}' and '{}'; one system takes each request type",
                        self.system(first).name,
                        system.name
                    );
                }
            }
        }
        for (from, sender) in self.systems() {
            for request in &sender.access.sends {
                if let Some(&to) = takers.get(request)
                    && to != from
                    && self.system(to).stage == sender.stage
                {
                    edges.push(Edge {
                        from,
                        to,
                        reason: format!("takes {request}"),
                    });
                }
            }
        }
        Ok(())
    }

    fn add_access_edges(&self, order: &StageOrders, edges: &mut Vec<Edge>) {
        for pair in self.unordered_pairs(order, edges) {
            if !pair.written_by_both.is_empty() {
                continue;
            }
            match (&pair.second_reads[..], &pair.first_reads[..]) {
                (names, []) => {
                    let reason = format!("reads {}", names.join(", "));
                    edges.push(Edge {
                        from: pair.first,
                        to: pair.second,
                        reason,
                    });
                }
                ([], names) => {
                    let reason = format!("reads {}", names.join(", "));
                    edges.push(Edge {
                        from: pair.second,
                        to: pair.first,
                        reason,
                    });
                }
                _ => {}
            }
        }
    }

    fn add_reset_edges(&self, edges: &mut Vec<Edge>) {
        for (from, first) in self.systems() {
            let Some(reset) = &first.before_writers_of else {
                continue;
            };
            for (to, writer) in self.systems() {
                if to != from && writer.stage == first.stage && writer.access.writes.contains(reset)
                {
                    let reason = format!("before writers of {}", reset.name());
                    edges.push(Edge { from, to, reason });
                }
            }
        }
    }

    fn add_scope_edges(&self, edges: &mut Vec<Edge>) -> Result<()> {
        for (index, scoped) in self
            .systems()
            .filter(|(_, system)| !system.writes_only_with.is_empty())
        {
            for (other_index, other) in self.systems() {
                let written_by_both = in_both(&scoped.access.writes, &other.access.writes);
                let names_the_scope = scoped.writes_only_with.iter().any(|name| {
                    let component = &Accessed::Component(name);
                    other.access.reads.contains(component)
                        || other.access.writes.contains(component)
                });
                if other_index == index
                    || other.stage != scoped.stage
                    || excludes(scoped, other)
                    || written_by_both.is_empty()
                    || names_the_scope
                {
                    continue;
                }
                // Sorted again for each pair: an edge added before may already order this one.
                let runs_before = self.find_runs_before(&self.sort_stages(edges)?, edges);
                if runs_before[index][other_index] || runs_before[other_index][index] {
                    continue;
                }
                let (from, to) = match scoped.scope_order {
                    ScopeOrder::AfterOthers => (other_index, index),
                    ScopeOrder::BeforeOthers => (index, other_index),
                };
                let reason = format!(
                    "'{}' writes {} only with {}",
                    scoped.name,
                    written_by_both.join(", "),
                    scoped.writes_only_with.join(", ")
                );
                edges.push(Edge { from, to, reason });
            }
        }
        Ok(())
    }

    fn systems_in(&self, stage: S) -> Vec<usize> {
        self.systems()
            .filter(|(_, system)| system.stage == stage)
            .map(|(index, _)| index)
            .collect()
    }

    fn sort_stages(&self, edges: &[Edge]) -> Result<StageOrders> {
        let mut waits_for = vec![0_usize; self.entries.len()];
        for edge in edges {
            waits_for[edge.to] += 1;
        }
        let priority = |&index: &usize| match self.tie_order_seed {
            Some(seed) => RandomStream::from_keys(&[seed, index as u64]).next_u64(),
            None => index as u64,
        };
        let sort = |stage| {
            let mut waiting = self.systems_in(stage);
            waiting.sort_by_key(priority);
            let mut placed = Vec::with_capacity(waiting.len());
            while !waiting.is_empty() {
                let Some(ready) = waiting.iter().position(|&index| waits_for[index] == 0) else {
                    return Err(Error::invalid(self.describe_cycle(&waiting, edges)));
                };
                let next = waiting.remove(ready);
                placed.push(next);
                for edge in edges.iter().filter(|edge| edge.from == next) {
                    waits_for[edge.to] -= 1;
                }
            }
            Ok(placed)
        };
        S::all().map(sort).collect()
    }

    fn describe_cycle(&self, waiting: &[usize], edges: &[Edge]) -> String {
        // Every waiting system waits for another waiting one, so going back over the edges comes round.
        let comes_from = |to: usize| {
            edges
                .iter()
                .find(|edge| edge.to == to && waiting.contains(&edge.from))
        };
        let mut visited = Vec::new();
        let mut path = Vec::new();
        let mut current = waiting[waiting.len() - 1];
        while !visited.contains(&current) {
            visited.push(current);
            let Some(edge) = comes_from(current) else {
                break;
            };
            path.push(edge);
            current = edge.from;
        }
        let start = visited
            .iter()
            .position(|&index| index == current)
            .unwrap_or(0);
        let mut cycle = format!("'{}'", self.system(current).name);
        for edge in path[start..].iter().rev() {
            cycle += &format!(" -> '{}' ({})", self.system(edge.to).name, edge.reason);
        }
        format!(
            "ordering cycle in stage {}: {cycle}. A system runs after the writers of what it reads; to read the value \
             of the last tick instead, add .before(...) with the writer",
            self.system(current).stage.name()
        )
    }

    /// For each pair of systems whether the first runs before the second because of the edges.
    fn find_runs_before(&self, order: &StageOrders, edges: &[Edge]) -> Vec<Vec<bool>> {
        let count = self.entries.len();
        let mut runs_before = vec![vec![false; count]; count];
        for stage in order {
            for &earlier in stage.iter().rev() {
                for edge in edges.iter().filter(|edge| edge.from == earlier) {
                    let through = runs_before[edge.to].clone();
                    let row = &mut runs_before[earlier];
                    row[edge.to] = true;
                    row.iter_mut()
                        .zip(through)
                        .for_each(|(reached, more)| *reached |= more);
                }
            }
        }
        runs_before
    }

    fn unordered_pairs(&self, order: &StageOrders, edges: &[Edge]) -> Vec<UnorderedPair> {
        let runs_before = self.find_runs_before(order, edges);
        let mut pairs = Vec::new();
        for stage in order {
            for (place, &first) in stage.iter().enumerate() {
                for &second in &stage[place + 1..] {
                    let (one, two) = (self.system(first), self.system(second));
                    if runs_before[first][second] || excludes(one, two) {
                        continue;
                    }
                    let pair = UnorderedPair {
                        first,
                        second,
                        written_by_both: in_both(&one.access.writes, &two.access.writes),
                        second_reads: in_both(&one.access.writes, &two.access.reads),
                        first_reads: in_both(&two.access.writes, &one.access.reads),
                    };
                    if !(pair.written_by_both.is_empty()
                        && pair.second_reads.is_empty()
                        && pair.first_reads.is_empty())
                    {
                        pairs.push(pair);
                    }
                }
            }
        }
        pairs
    }

    fn check_sharers_are_ordered(&self, order: &StageOrders, edges: &[Edge]) -> Result<()> {
        let describe = |pair: UnorderedPair| {
            let first = self.system(pair.first);
            let conflict = if pair.written_by_both.is_empty() {
                let (first_reads, second_reads) =
                    (pair.first_reads.join(", "), pair.second_reads.join(", "));
                format!("each reads what the other writes ({first_reads}, {second_reads})")
            } else {
                format!("both write {}", pair.written_by_both.join(", "))
            };
            format!(
                "systems '{}' and '{}' ({}) have no order, but {conflict}: add .after(...) or .before(...) to one of them",
                first.name,
                self.system(pair.second).name,
                first.stage.name()
            )
        };
        let unordered: Vec<_> = self
            .unordered_pairs(order, edges)
            .into_iter()
            .map(describe)
            .collect();
        if !unordered.is_empty() {
            bail!("{}", unordered.join("; "));
        }
        Ok(())
    }

    // Running

    pub fn run_stage(&mut self, stage: S, world: &mut World) -> Result<()> {
        if self.schedule.is_none() {
            self.build().context("the system schedule does not build")?;
        }
        let place = S::all().position(|known| known == stage).unwrap_or(0);
        let order = self
            .schedule
            .as_ref()
            .map_or(&[][..], |schedule| &schedule.order[place]);
        let rules = stage.rules();
        let time = world.resource::<FixedTime>().cloned();
        let stops = |in_pause| {
            let Some(time) = time.as_ref().filter(|_| rules.on_fixed_tick) else {
                return false;
            };
            match in_pause {
                WhilePaused::Stops => time.is_paused(),
                WhilePaused::RunsInGamePause => time.is_paused_by_tools(),
                WhilePaused::RunsInAnyPause => false,
            }
        };
        for &index in order {
            let Entry { system, timing, .. } = &mut self.entries[index];
            if stops(system.in_pause) {
                continue;
            }
            let started = Measuring::is_on().then(Instant::now);
            world.is_running_system.set(true);
            (system.run)(world);
            world.is_running_system.set(false);
            timing.run_count += 1;
            let Some(started) = started else { continue };
            let elapsed_ms = started.elapsed().as_secs_f64() * 1000.0;
            timing.timed_runs += 1;
            timing.last_ms = elapsed_ms;
            timing.frame_ms += elapsed_ms;
            timing.total_ms += elapsed_ms;
            timing.max_ms = timing.max_ms.max(elapsed_ms);
        }
        if rules.changes_structure {
            world.apply_commands();
        }
        Ok(())
    }

    // Looking at it

    /// Empty until it is built.
    pub fn stage_order(&self, stage: S) -> Vec<&str> {
        let Some(schedule) = &self.schedule else {
            return Vec::new();
        };
        let place = S::all().position(|known| known == stage).unwrap_or(0);
        schedule.order[place]
            .iter()
            .map(|&index| &*self.system(index).name)
            .collect()
    }
    /// The names of the components that its systems write.
    pub fn written_components(&self, stage: S) -> BTreeSet<&'static str> {
        let writers = self.systems().filter(|(_, system)| system.stage == stage);
        writers
            .flat_map(|(_, system)| &system.access.writes)
            .filter_map(|data| match data {
                Accessed::Component(name) => Some(*name),
                Accessed::Message(_) | Accessed::Resource(_) => None,
            })
            .collect()
    }

    fn describe_runs_after(&self, index: usize, edges: &[Edge], runs_before: &[Vec<bool>]) -> Json {
        let is_implied = |edge: &Edge| {
            edges
                .iter()
                .any(|other| other.to == index && runs_before[edge.from][other.from])
        };
        let direct = edges
            .iter()
            .filter(|edge| edge.to == index && !is_implied(edge));
        let describe = |edge: &Edge| {
            json_object! { "system": &*self.system(edge.from).name, "because": &edge.reason }
        };
        Json::Array(direct.map(describe).collect())
    }

    pub fn inspect(&self) -> Json {
        let runs_before = self
            .schedule
            .as_ref()
            .map(|schedule| self.find_runs_before(&schedule.order, &schedule.edges));
        let mut stages = Json::object();
        let mut sync_points = vec!["frame_start".to_owned()];
        for (place, stage) in S::all().enumerate() {
            let order = match &self.schedule {
                Some(schedule) => schedule.order[place].clone(),
                None => self.systems_in(stage),
            };
            let mut systems = Json::array();
            for index in order {
                let Entry {
                    system,
                    is_sync_point,
                    timing,
                } = &self.entries[index];
                let runs_after = match (&self.schedule, &runs_before) {
                    (Some(schedule), Some(runs_before)) => {
                        self.describe_runs_after(index, &schedule.edges, runs_before)
                    }
                    _ => Json::array(),
                };
                let mut described = json_object! {
                    "name": &*system.name,
                    "sync_point": *is_sync_point,
                    "after": texts_of(&system.after),
                    "before": texts_of(&system.before),
                    "runs_after": runs_after,
                    "reads": names_of(&system.access.reads),
                    "writes": names_of(&system.access.writes),
                    "sends": &system.access.sends[..],
                    "takes": &system.access.takes[..],
                    "run_count": timing.run_count,
                };
                if stage.rules().on_fixed_tick {
                    described.set("while_paused", system.in_pause.name());
                }
                systems.push(described);
            }
            stages.set(stage.name(), systems);
            if stage.rules().changes_structure {
                let points = self
                    .entries
                    .iter()
                    .filter(|entry| entry.is_sync_point && entry.system.stage == stage);
                sync_points.extend(points.map(|entry| entry.system.name.to_string()));
                sync_points.push(format!("{}.end", stage.name()));
            }
        }
        json_object! {
            "built": self.is_built(),
            "sync_points": sync_points,
            "build_error": self.build_error.clone(),
            "system_count": self.entries.len(),
            "tie_order_seed": self.tie_order_seed,
            "stages": stages,
        }
    }
}
