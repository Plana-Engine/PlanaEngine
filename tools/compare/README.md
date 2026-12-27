# Comparing with the C++ engine

`cpp/oracle.cpp` and the crate `plana_compare` are one program in two languages: they do the same commands (load a scene, edit, copy, save) with their engine and write what came out.
`compare.py` gives both the same input and reports every difference.

```
git worktree add ../PlanaEngine.worktrees/cpp <reference commit>         # the C++ engine, built as headless-debug
python3 -B tools/compare/build_cpp.py <that checkout>                       # its program: scratch/compare/oracle
python3 -B tools/compare/compare.py --cpp <that checkout> types             # what every component type says of itself
python3 -B tools/compare/compare.py --cpp <that checkout> content           # every scene and prefab of the engine and the games
python3 -B tools/compare/compare.py --cpp <that checkout> random            # sequences of random commands
python3 -B tools/compare/compare.py --cpp <that checkout> damaged           # broken scenes, prefabs, edits and clipboards
python3 -B tools/compare/compare.py --cpp <that checkout> bytes             # files with broken bytes
python3 -B tools/compare/compare.py --cpp <that checkout> shrink random showcase 1 40 17   # the shortest case that still differs
```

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

How fast both do the same steps with 100,000 entities (release builds, so the checkout is configured as headless-release):

```
python3 -B tools/compare/build_cpp.py --speed <that checkout> && scratch/compare/speed
cargo run --release -p plana_compare --example speed
```

`src/game_components.rs` stands for the components of modules that are not ported.
`generate_components.py` writes it from what the C++ program says of them; when a module is ported, its real components take their place.
Differences that are meant are named in `MEANT` in `compare.py`, with the reason.
