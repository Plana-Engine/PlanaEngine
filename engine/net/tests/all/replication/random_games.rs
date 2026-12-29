//! Hosts and guests on a bad line, where the host changes things in random order.

use plana_core::random_plays::check_random_plays;

use super::*;

const MOST_GUESTS: usize = 3;

#[derive(Clone, Copy, Debug)]
enum Cover {
    Nothing,
    Fire { lit_by: usize },
    Blaze { heat: f32 },
    Water { depth: f32 },
}

/// A `thing` counts through what was spawned, gone things included.
#[derive(Clone, Debug)]
enum Step {
    /// Comes first: which packets the line loses.
    Line {
        seed: u64,
    },
    Wait {
        ticks: u32,
    },
    Join,
    Spawn {
        x: f64,
    },
    Despawn {
        thing: usize,
    },
    Move {
        thing: usize,
        x: f64,
    },
    Live {
        thing: usize,
        points: f32,
        mood: String,
    },
    Cover {
        thing: usize,
        with: Cover,
    },
    Give {
        thing: usize,
        to: usize,
    },
    /// The machine that owns it moves it.
    Steer {
        thing: usize,
        by_m: f64,
        ticks: u32,
    },
    Wave {
        number: u32,
    },
    /// Rules that also run on a guest, which decides nothing.
    Meddle {
        guest: usize,
        thing: usize,
    },
}

fn make_steps(random: &mut RandomStream) -> Vec<Step> {
    let mut index = |count: i32| random.next_i32_in(0, count - 1);
    let mut step = || {
        let thing = index(12) as usize;
        let (small, x) = (index(100), f64::from(index(100)) - 50.0);
        match index(16) {
            0..3 => Step::Wait {
                ticks: 1 + index(20) as u32,
            },
            3 => Step::Join,
            4 | 5 => Step::Spawn { x },
            6 => Step::Despawn { thing },
            7 => Step::Move { thing, x },
            8 => Step::Live {
                thing,
                points: small as f32,
                mood: format!("mood {small}"),
            },
            9..12 => Step::Cover {
                thing,
                with: match index(4) {
                    0 => Cover::Nothing,
                    1 => Cover::Fire {
                        lit_by: index(12) as usize,
                    },
                    2 => Cover::Blaze { heat: small as f32 },
                    _ => Cover::Water {
                        depth: small as f32,
                    },
                },
            },
            12 => Step::Give {
                thing,
                to: index(MOST_GUESTS as i32 + 1) as usize,
            },
            13 => Step::Steer {
                thing,
                by_m: x * 0.01,
                ticks: 1 + index(20) as u32,
            },
            14 => Step::Wave {
                number: small as u32,
            },
            _ => Step::Meddle {
                guest: 1 + index(MOST_GUESTS as i32) as usize,
                thing,
            },
        }
    };
    let steps: Vec<Step> = (0..60).map(|_| step()).collect();
    let line = Step::Line {
        seed: random.next_u64(),
    };
    std::iter::once(line).chain(steps).collect()
}

struct Session {
    game: Game,
    things: Vec<Uuid>,
}

impl Session {
    fn tick(&mut self, count: u32) {
        for _ in 0..count {
            self.game.tick(1);
            self.check_rules();
        }
    }
    fn check_rules(&self) {
        for machine in &self.game.machines {
            machine.world.check_all_rules().unwrap();
        }
    }

    fn living(&mut self, thing: usize) -> Option<Uuid> {
        let thing = *self.things.get(thing)?;
        self.game.host().has(thing).then_some(thing)
    }
    fn owner(&mut self, thing: Uuid) -> usize {
        let host = self.game.host();
        host.world.expect::<Replicated>(host.find(thing)).owner_peer as usize
    }

    fn play(&mut self, step: &Step) {
        match step {
            Step::Line { .. } => {}
            Step::Wait { ticks } => self.tick(*ticks),
            Step::Join => self.join(),
            Step::Spawn { x } => {
                let at = WorldPosition::new(*x, 0.0, 0.0);
                let spawned = self.game.host().spawn_crate(SpawnOptions::at(at));
                self.things.push(spawned);
            }
            Step::Wave { number } => {
                let score = self.game.host().world.resource_mut::<Score>();
                score.unwrap().wave = *number;
            }
            Step::Despawn { thing }
            | Step::Move { thing, .. }
            | Step::Live { thing, .. }
            | Step::Cover { thing, .. }
            | Step::Give { thing, .. }
            | Step::Steer { thing, .. }
            | Step::Meddle { thing, .. } => {
                if let Some(thing) = self.living(*thing) {
                    self.change(thing, step);
                }
            }
        }
    }

    fn join(&mut self) {
        let guests = self.game.machines.len();
        if guests > MOST_GUESTS {
            return;
        }
        self.game.join();
        // The host numbers its guests in the order in which they get through.
        while self.game.host().peer_of.len() < guests {
            self.tick(1);
        }
    }

    fn change(&mut self, thing: Uuid, step: &Step) {
        let owner = self.owner(thing);
        let machine_count = self.game.machines.len();
        let host = self.game.host();
        let entity = host.find(thing);
        match step {
            Step::Despawn { .. } => host.world.despawn(entity),
            Step::Move { x, .. } => {
                let mut transform = host.world.get_mut::<Transform>(entity).unwrap();
                transform.edit(|transform| {
                    transform.position.x = *x;
                    transform.mark_teleported();
                });
            }
            Step::Live { points, mood, .. } => {
                let life = host.life_mut(thing);
                (life.points, life.mood) = (*points, mood.clone());
            }
            Step::Cover { with, .. } => self.cover(entity, *with),
            Step::Give { to, .. } if *to < machine_count => host.give_to(thing, *to as u32),
            Step::Steer { by_m, ticks, .. } => {
                for _ in 0..*ticks {
                    self.game.tick_with(1, owner, |machine| {
                        if machine.has(thing) {
                            machine.move_to(thing, machine.x(thing) + by_m);
                        }
                    });
                    self.check_rules();
                }
            }
            Step::Meddle { guest, .. } if *guest < machine_count => {
                self.game.tick_with(1, *guest, |guest| {
                    if guest.has(thing) {
                        guest.life_mut(thing).points = 77.0;
                        let entity = guest.find(thing);
                        let commands = guest.world.commands();
                        commands.despawn(entity);
                    }
                });
                self.check_rules();
            }
            _ => {}
        }
    }

    fn cover(&mut self, entity: EntityId, with: Cover) {
        let lit_by = match with {
            Cover::Fire { lit_by } => self.living(lit_by),
            _ => None,
        };
        let world = &mut self.game.host().world;
        world.remove::<Blaze>(entity);
        world.remove::<Burning>(entity);
        world.remove::<Wet>(entity);
        match with {
            Cover::Nothing => {}
            Cover::Fire { .. } => {
                let lighter = lit_by.and_then(|lighter| world.entities().find_by_uuid(lighter));
                let lit_by = lighter.map(|lighter| world.entities().make_ref(lighter));
                let lit_by = lit_by.unwrap_or_default();
                world.insert(entity, Burning { lit_by });
            }
            Cover::Blaze { heat } => {
                world.insert(entity, Burning::default());
                world.insert(entity, Blaze { heat });
            }
            Cover::Water { depth } => world.insert(entity, Wet { depth }),
        }
    }

    /// Once nothing changes any more.
    fn check_everyone_agrees(&mut self) {
        self.tick(180);
        let [host, guests @ ..] = &self.game.machines[..] else {
            panic!("a game has a host");
        };
        for (index, guest) in guests.iter().enumerate() {
            let name = format!("of guest {}", index + 1);
            assert_eq!(guest.wave(), host.wave(), "{name}");
            let count = |machine: &Machine| machine.world.entities().count();
            assert_eq!(count(guest), count(host), "{name}");
            for &thing in &self.things {
                assert_eq!(guest.has(thing), host.has(thing), "{thing} {name}");
                if host.has(thing) {
                    assert_eq!(seen(guest, thing), seen(host, thing), "{thing} {name}");
                    assert!((guest.x(thing) - host.x(thing)).abs() < 0.002, "{name}");
                }
            }
        }
    }
}

/// What every machine sees of a thing, besides its place.
fn seen(machine: &Machine, thing: Uuid) -> String {
    let (world, entity) = (&machine.world, machine.find(thing));
    let life = machine.life(thing);
    let lit_by = world.get::<Burning>(entity).map(|burning| {
        let lighter = world.entities().resolve(&burning.lit_by);
        lighter.and_then(|lighter| world.entities().uuid(lighter))
    });
    let heat = world.get::<Blaze>(entity).map(|blaze| blaze.heat);
    let depth = world.get::<Wet>(entity).map(|wet| wet.depth);
    let owner = world.expect::<Replicated>(entity).owner_peer;
    let (points, mood) = (life.points, &life.mood);
    format!(
        "{points} points, {mood}, lit by {lit_by:?}, heat {heat:?}, depth {depth:?}, owner {owner}"
    )
}

#[test]
fn whatever_the_host_does_every_machine_sees_the_same_in_the_end() {
    check_random_plays(12, make_steps, |steps| {
        let line = match steps {
            [Step::Line { seed }, ..] => bad_line(*seed),
            _ => LoopbackOptions::default(),
        };
        let mut session = Session {
            game: Game::new(line),
            things: Vec::new(),
        };
        steps.iter().for_each(|step| session.play(step));
        session.check_everyone_agrees();
    });
}
