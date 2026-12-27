# Comparing with the C++ engine

`cpp/oracle.cpp` and the crate `plana_compare` are one program in two languages: they do the same commands (load a scene, edit, copy, save) with their engine and write what came out.
`compare.py` gives both the same input and reports every difference.

```
git worktree add ../PlanaEngine.worktrees/cpp 57eff3a1                    # the last C++ engine, built as headless-debug
python3 -B tools/compare/build_cpp.py <that checkout>                       # its program: scratch/compare/oracle
python3 -B tools/compare/compare.py --cpp <that checkout> types             # what every component type says of itself
python3 -B tools/compare/compare.py --cpp <that checkout> content           # every scene and prefab of the engine and the games
python3 -B tools/compare/compare.py --cpp <that checkout> random            # sequences of random commands
python3 -B tools/compare/compare.py --cpp <that checkout> damaged           # broken scenes, prefabs, edits and clipboards
python3 -B tools/compare/compare.py --cpp <that checkout> bytes             # files with broken bytes
python3 -B tools/compare/compare.py --cpp <that checkout> shrink random showcase 1 40 17   # the shortest case that still differs
```

Modules that need no scene file have a program of their own, `cpp/modules.cpp` and `plana_compare modules`:

```
python3 -B tools/compare/build_cpp.py --modules <that checkout> && cargo build --release -p plana_compare
python3 -B tools/compare/compare_modules.py --count 300 particles           # effects, damaged effects, patches, spawning
python3 -B tools/compare/compare_modules.py --count 30 net                  # three machines over a bad line, every tick
```

Rust packs what it sends a little differently, so an entity or a value can now and then arrive in the packet before or after the one it has in C++ and differ for some ticks.
To tell that from a fault, make Rust send as C++ does for a run, and no difference may be left, in the bytes either:

- `SharedOwner::version` starts at 1: C++ also sends an empty owner for what is never handed over.
- The fields of an item go out in the order in which they were added to it: C++ puts those of a component added later last.

The corrections of a pose (IK, foot lock, lean, landing, spring bones, MMD rigs) on random skeletons, poses and settings, within 1 mm, 0.1 degrees and 0.0001 of a number:

```
python3 -B tools/compare/build_cpp.py --pose <that checkout> && scratch/compare/pose > scratch/compare/pose.txt
cargo run -p plana_compare --example pose scratch/compare/pose.txt
```

Twenty characters that walk, turn, stop, jump, act, look and reach, with every kind of player on a mannequin and on a VRM model, after each tick (both checkouts need the cooked `mpfb2_human` and `vroid_sample_a`):

```
scratch/compare/animation <that checkout>/content 1200 > scratch/compare/animation.txt
cargo run --release -p plana_compare --example animation scratch/compare/animation.txt
```

A strand of hair that just touches the body can turn by a degree from one rounding step in its position, so a few `model` results of the VRM model may be off.
A graph with `MovingLandLeaveSec` leaves the landing of a running jump early when the character is asked to stop or to walk; C++ does not know the field and plays the landing to its end.
For the comparison, `humanoid_motion_matching.animgraph.json` comes from the C++ checkout.

The pictures of the two renderers, in scenes that `compare_pictures.py` describes; `scratch/compare/drawn` then has the C++ picture, the Rust one and 16 times their difference side by side.
It needs the C++ checkout configured as headless-release, and cooks what the scenes show into `scratch/compare/content` when that is not there:

```
python3 -B tools/compare/build_cpp.py --pictures <that checkout>
cargo build -p plana_cooker && cargo build -p plana_compare --example pictures
python3 -B tools/compare/compare_pictures.py                                # or only the scenes that are named after it
```

Whole levels of the engine and the games, from their own camera or from a view that `--levels <file>` names (`from`, `to`, `fov_y_deg`, `ticks`; the names are those of `levels()` in the program).
Both sides read the assets that are cooked in the C++ checkout, as the Rust cooker rounds HDR pictures and reads the shade colors of VRM 0.x differently on purpose.
Cook them with the Rust cooker, its own models of characters too: C++ cooks skirts and coats for its cloth physics, and Rust then draws them wrong:

```
python3 -B tools/compare/build_cpp.py --levels <that checkout> && cargo build --release -p plana_compare --example levels
python3 -B tools/compare/compare_levels.py --cpp <that checkout>            # or only the levels that are named after it
```

At tick 0 both draw the same scene; later the bodies of physics are elsewhere.
`--ticks 60` lets the game run before the picture, `--without gi decals` leaves effects out to find the one that differs (the names are in `turn_off_effects`), and `--no-rays` draws as on a graphics card without ray tracing (the C++ checkout needs `cpp/no_rays.patch` for it).
Both programs print the middle time of each pass on the graphics card; `"settled": true` in a level also draws until its light has settled and prints how long that took.
On a software driver the speed of the computer changes from minute to minute, so compare times only of two runs side by side, each with its own cores (`taskset -c 0,1`, `LP_NUM_THREADS=2`), and then with the cores swapped.
Draw both sides with the same graphics driver: between Mesa 25.2 and 26.2 the edges and highlights of hair already differ in 1.4% of the pixels.

Moving scenes, with a camera that moves and cuts or with a player who walks: a picture of every third tick, how far each is apart, and how much each engine changed since the picture before.
Ghosting, flicker, and shadows or levels of detail that pop show there as a jump of only one engine:

```
python3 -B tools/compare/compare_levels.py --cpp <that checkout> --levels tools/compare/scenes/moving.levels.json
```

The sound mixer: every cooked sound, then random commands on several streams, sample by sample (release build of the C++ engine with cooked content):

```
python3 -B tools/compare/build_cpp.py --audio <that checkout> && cargo build --release -p plana_compare --example audio
python3 -B tools/compare/compare_audio.py --cpp-content <that checkout> --scripts 400
```

The scripts leave out what the C++ mixer does wrong: with several streams open, a sound with a delay, a direction, a filter or effects starts there up to 480 frames late.

The commands of agents: written plays and random ones of someone who edits, undoes, saves and plays a small scene, with the answers and the files that come out (`plana` is that of the C++ checkout):

```
cargo build -p plana_compare --example agent && cargo build -p plana_cooker
python3 -B tools/compare/compare_agent.py --cpp <that checkout>/build/headless-debug/bin/plana --random 40
```

`agent_content_cases.py` holds the requests about materials, particle effects, playtests, captures and imports.
What remains there comes from one fault of C++: a material that got the values it had, or whose change was undone, counts as changed and makes undo steps without a change.

How fast both do the same steps with 100,000 entities (release builds, so the checkout is configured as headless-release):

```
python3 -B tools/compare/build_cpp.py --speed <that checkout> && scratch/compare/speed
cargo run --release -p plana_compare --example speed
```

One tick at a time, system by system, from the same state (release build of the C++ engine; `--ticks` leaves its Editor out):

```
python3 -B tools/compare/build_cpp.py --ticks <that checkout>               # its program: scratch/compare/ticks
python3 -B tools/compare/compare_ticks.py --cpp <that checkout>             # engine and the three sample games; name some to do only those
python3 -B tools/compare/compare_ticks.py --cpp <that checkout> --recorded engine   # only the Rust side again
```

`cpp/ticks.cpp` plays the playtest of a sample game, or a scene of `scenes/` with the requests in its `.plan.json`, and writes the state of the World at the start of a tick and what each system changed.
`examples/ticks.rs` loads the state before a system, runs that system alone and compares: 1 mm, 0.1 degrees, 0.0001 of a number, and everything else equal.
A system that is only in C++ is listed as "not ported", and components, resources and messages that Rust does not know are left out.
The systems of physics are not compared, because Rapier moves bodies by other rules than Jolt.
A new wait between two ambient sounds is not compared, because it comes from random numbers that are not recorded.
A system with a new name goes into `RENAMED`; a state that is in no component is made again in `Comparison::run`, as the bodies and the navigation mesh are.

`src/game_components.rs` stands for the components of modules that are not ported.
`generate_components.py` writes it from what the C++ program says of them; when a module is ported, its real components take their place.
Differences that are meant are named in `MEANT` in `compare.py`, with the reason.
