# Rapier in place of Jolt

The Rust engine uses Rapier with its defaults and built-in features. We add code of our own only for what Rapier does not have, and change a default only where it is broken. Speed is improved later, if a game needs it. This trial shows what that gives compared with the C++ engine on Jolt.

`cargo test --release` runs the tests, `cargo run --release -- <command>` makes the tables.

## What to build into the engine

| Part | Take |
| --- | --- |
| Crate | `rapier3d-f64` 0.36.1 with `enhanced-determinism`, `parallel`, `serde-serialize`. With `rapier3d` (f32) a character sinks 3 cm into a lift 2 km from the origin. |
| World | `PhysicsWorld` with its defaults |
| Ragdolls | one `GenericJoint` per joint with Rapier's limits, no contacts between the two bodies of a joint |
| Cloth | `SoftBodyBuilder::trimesh`, held where it is sewn on, against kinematic capsules (`cloth/soft_body.rs`) |
| Characters | `KinematicCharacterController` |

**The one default to change:** `normalized_linear_threshold` of a ragdoll's limbs, 0.2 instead of 0.05. With 0.05, 18 of 96 ragdolls were still awake after 30 s. With 0.2, 94 slept within 10 s and all within 30 s.

**Values that describe the thing, not the solver:** the cloth's `particle_radius` is its thickness (6 mm), and `linear_damping(1.0)` is the drag of the air.

**Code of our own, because Rapier has none:**

- `Character::ride`: a character goes along with the platform under its feet.
- `water.rs`: buoyancy.

## Rules for the code around Rapier

- **Step one world at a time in a job pool**, or give each world a pool of one thread (`map_worlds`). A step waits for a job of its own pool, so as many worlds at once as the pool has threads wait for each other for ever.
- **Move characters after the step of the world**, first along with their platform.
- **Lift a floating body with forces, not impulses.** Gravity is spread over the small steps of a tick, an impulse is not, so a body at rest would report 6 cm/s and never sleep.

## Known weaknesses

- Arms and legs of a ragdoll can turn far past their limit when they hit something, and sometimes come to rest that way. Rapier measures the twist around the first body's axis, and stops each fast body alone at its first impact.
- Cloth costs about eight times as much as with Jolt, and trembles more on a standing character.
- Wind on cloth is not tried.
- A running character on a height field costs eleven times as much as with Jolt.

If a game needs more, commit `011e505d` has tried answers in this folder: ragdoll settings with a gap of 13 mm and 14° past the limit at worst, a cloth solver that costs 380 to 610 µs, and a note on a character controller built on contact queries.

## Ragdolls

96 falls of 10 s (flat ground, stairs, a ledge) with the engine's 11 limbs and joints. Gap between the two ends of a joint, angle past its limit, time until all limbs rest. Cost per ragdoll and tick on one thread.

| | Gap p50 / p99 / max mm | Past limit p99 / max | At rest p50 / p90 s | µs |
| --- | --- | --- | --- | --- |
| Jolt, the engine's settings | 0.00 / 2.96 / 52.2 | 1.5° / 18° | 1.77 / 2.30 | 100 |
| Rapier | 0.16 / 3.55 / 133.8 | 12.9° / 138° | 2.17 / 3.42 | 78 |

## Cloth

Three avatars of the engine that walk, run, turn round and stop (about 220 cloth vertices, 780 ticks). Trembling is the change of the movement from tick to tick, relative to the body. Values for flora / lumen / mora.

| | Trembling at rest p99 mm | Stretch p99 % | Deepest in a leg mm | µs |
| --- | --- | --- | --- | --- |
| Jolt, the engine's settings | 1.7 / 1.8 / 3.8 | 29 / 34 / 17 | 62 / 52 / 69 | 630 / 560 / 430 |
| Rapier | 11.2 / 15.1 / 2.9 | 12 / 13 / 12 | 0 / 0 / 0 | 4750 / 4860 / 3870 |

## Speed

Milliseconds per tick on 4 cloud cores, the mean of 5 s. Nothing sleeps. The times vary between runs.

| | Jolt, 1 / 4 threads | Rapier, 1 / 4 threads |
| --- | --- | --- |
| Pile of 2,000 bodies | 11.2 / 5.1 | 18.7 / 6.3 |
| 24 ragdolls | 2.0 / 0.8 | 1.6 / 1.1 |
| 96 ragdolls | 8.3 / 2.6 | 7.2 / 3.8 |

| One character, µs per tick | Jolt | Rapier |
| --- | --- | --- |
| Stands on a level floor / a height field | 0.8 / 4.1 | 3.8 / 30 |
| Runs on a level floor / a height field | 1.1 / 8.4 | 9.5 / 93 |

A crate in the water costs 0.3 µs per tick.

## Equal replays

The same world gives the same bits with 1, 2 and 4 threads and on Linux and Windows. A world that is stored with serde and restored goes on with the same bits.

## Where the comparison comes from

The poses of Jolt and the recordings of the avatars come from small C++ programs against the C++ engine. They are not kept here. `write-falls` writes the falls that both sides simulate.
