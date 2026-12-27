# Rapier in place of Jolt

The Rust engine uses Rapier. This trial finds the settings with which it does what the C++ engine does with Jolt, and what the engine has to add. Everything runs with `cargo test --release` and, for the tables, `cargo run --release -- <command>`.

**Result:** Rapier 0.36.1 carries ragdolls, height fields, floating bodies, equal replays and piles of bodies. Cloth is better in a small solver of our own. The character controller works, but is slow on height fields.

## What to build into the engine

| Part | Take |
| --- | --- |
| Numbers | `rapier3d-f64` with `enhanced-determinism`, `parallel`, `serde-serialize`. With `rapier3d` (f32) a character sinks 3 cm into a lift 2 km from the origin. |
| World | `num_solver_iterations` 4 (default), `num_internal_pgs_iterations` 2 |
| Limbs of a ragdoll | `additional_solver_iterations(4)`, `soft_ccd_prediction(1.0)` |
| Ball joints of a ragdoll | two joints each, see below |
| Cloth | `cloth/own.rs`: 4 substeps with 1 iteration, stretch compliance 1e-6, bend compliance 100 |
| Characters | Rapier's controller is right for a few. For crowds on height fields write one on contact queries. |
| Water | `water.rs`, as forces and not as impulses |

## Faults of Rapier that cost time to find

- **A limb stops alone at its first impact.** Rapier stops every fast body where it first touches something fixed, also with `ccd_enabled` off. The rest of the ragdoll moves on, and the joint gapes for a tick. A physics hook that answers `None` for a limb during that sweep prevents it (`RagdollHooks`); `soft_ccd_prediction` then catches the limb in time. Loose bodies keep the stop: with the prediction alone, small boxes fall through a height field.
- **The twist limit slips.** Rapier measures the twist around the first body's axis, so an arm stretched far to the side turns right round. A second joint holds the twist around the axis halfway between both bodies, and `Ragdoll::follow_swing` places it before every step. That joint also carries the friction, which Rapier cannot give an axis with a cone limit.
- **Two worlds in one job pool hang.** A step waits for a job of its own pool. As many worlds at once as the pool has threads wait for each other for ever. Step one world at a time in the pool, or give each world a pool of one thread (`map_worlds`).
- **Lift from an impulse leaves a drift.** Gravity is spread over the small steps of a tick, an impulse is not, so a floating body at rest reports 6 cm/s and never sleeps.
- **A character on a level floor can stop for a tick.** Rounding decides whether the floor counts as a slope to stand still on. Lifting the feet by 1 mm before the move prevents it.
- **A character does not ride a platform.** Move characters after the step of the world, first along with the body under their feet (`Character::ride`).
- **Multibody joints** cost ten times as much and break their limits by up to 100 degrees.
- **Soft bodies** cannot hold a cloth near its bones or limit its distance from where it is sewn on. With passes of our own for that they are calm, but cost more than twice as much as `cloth/own.rs`.

## Ragdolls

96 falls of 10 s (flat ground, stairs, a ledge), the engine's 11 limbs and joints. Gap between the two ends of a joint, angle past its limit, time until all limbs rest. Cost per ragdoll and tick on one thread.

| | Gap p50 / p99 / max mm | Past limit p99 / max | At rest p50 / p90 s | µs |
| --- | --- | --- | --- | --- |
| Jolt, the engine's settings | 0.00 / 2.96 / 52.2 | 1.5° / 18° | 1.77 / 2.30 | 100 |
| Rapier, defaults | 0.16 / 3.43 / 123.0 | 12.9° / 177° | 2.25 / 3.35 | 98 |
| Rapier, 4 more iterations | 0.04 / 1.16 / 47.6 | 5.2° / 138° | 2.17 / 3.27 | 150 |
| **Rapier, as above** | **0.02 / 0.30 / 13.4** | **0.2° / 14°** | **1.88 / 2.50** | **166** |
| the same with 8 more iterations | 0.01 / 0.13 / 7.1 | 0.1° / 10° | 1.88 / 2.68 | 239 |

## Cloth

Three avatars of the engine that walk, run, turn round and stop (about 220 cloth vertices, 780 ticks). Trembling is the change of the movement from tick to tick, relative to the body. Values for flora / lumen / mora.

| | Trembling at rest p99 mm | Stretch p99 % | Deepest in a leg mm | µs |
| --- | --- | --- | --- | --- |
| Jolt, the engine's settings | 1.7 / 1.8 / 3.8 | 29 / 34 / 17 | 62 / 52 / 69 | 630 / 560 / 430 |
| **Own solver, 4 substeps** | **1.5 / 1.3 / 3.5** | **12 / 14 / 12** | **0 / 0 / 0** | **380 to 610** |
| Rapier soft body and our passes | 1.4 / 1.2 / 2.7 | 19 / 20 / 22 | 0 / 0 / 0 | 1300 to 1450 |

## Speed

Milliseconds per tick on 4 cloud cores, the mean of 5 s. Nothing sleeps, as it would in a game. The times vary by about a tenth between runs.

| | Jolt, 1 / 4 threads | Rapier f64, 1 / 4 threads | Rapier f32, 1 / 4 threads |
| --- | --- | --- | --- |
| Pile of 2,000 bodies | 14.2 / 6.1 | 25.0 / 9.0 | 15.5 / 7.2 |
| 8 ragdolls | 0.7 / 0.4 | 1.2 / 1.4 | |
| 24 ragdolls | 2.1 / 1.0 | 5.1 / 2.9 | |
| 96 ragdolls | 11.4 / 2.7 | 18.8 / 13.2 | 16.3 / 11.0 |

Ragdolls gain little from threads: Rapier solves joints on one thread unless 64 of them can be solved side by side. Lowering that number in Rapier did not help, the threads then wait for each other. A ragdoll sleeps within 5 s of its fall and then costs nothing, so this matters from about 20 that fall at the same moment.

| One character, µs per tick | Jolt | Rapier |
| --- | --- | --- |
| Stands on a level floor / a height field | 0.8 / 4.1 | 3.4 / 28 |
| Runs on a level floor / a height field | 1.1 / 8.4 | 6.1 / 91 |

One sweep of the capsule over a height field takes about 40 µs, and a move needs several. All contacts of the capsule with the same ground take 7 µs, so a controller that collects them once and slides along them, as Jolt's does, should come close to Jolt.

A crate in the water costs 0.4 µs per tick.

## Equal replays

The same world gives the same bits with 1, 2 and 4 threads and on Linux and Windows. A world that is stored with serde and restored goes on with the same bits.

## Where the comparison comes from

The poses of Jolt and the recordings of the avatars come from small C++ programs against the C++ engine. They are not kept here. `write-falls` writes the falls that both sides simulate.
