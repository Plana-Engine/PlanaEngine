# Hot Reload of game code

Edits the source of a game while it runs, builds it, and goes on with the new code: `cargo run`.

| Part | What it is |
| --- | --- |
| `engine` | One dynamic library with everything that a game may use. In the real engine: the module crates stay as they are, and this one re-exports them. |
| `game` | About 2,100 lines, as much as the horror sample. |
| `host` | The running program. It edits, builds, loads, moves the world over as JSON, and checks the result. |

## Rules that make it safe

- Program, engine and game come from one `cargo build` with the same features. If the engine library on disk is no longer the one that runs, the program asks for a restart and does not load the game: Rust checks no layouts when it loads a library.
- The game is loaded from a copy, so the next build can write the file.
  On Windows the running program and engine library also step aside, with their time kept, or cargo builds everything again.
- A loaded game library stays until the program ends. Names and type descriptions in it are `'static`.
- The old world, its systems and its snapshots go before the new code runs on. An old and a new version of a type have the same `TypeId`, but not always the same layout.
- `-C prefer-dynamic` is the one switch. With it the program uses the dynamic engine library; without it (a game that ships) the same sources give one static program.

## Measured on GitHub's runners

From save to swapped, with incremental builds. The lower number is a changed constant, the higher one a changed struct.

| Runner | Outside crates in the engine library | Linker | Seconds | Exports of the engine library |
| --- | --- | --- | --- | --- |
| Windows | none | Microsoft | 1.7 to 4.0 | 2,441 |
| Windows | none | rust-lld | 1.1 to 2.6 | 2,441 |
| Windows | wgpu, Rapier, navmesh, text, images, sound | Microsoft | 2.3 to 7.1 | 18,362 of at most 65,535 |
| Windows | the same | rust-lld | 1.8 to 3.6 | 18,362 |
| Linux | none | default | 0.7 to 1.6 | |

Loading the library and moving 300 entities over takes about 0.01 s of it; the rest is the build.
These are not the numbers of the PC on which the C++ engine was measured (3.9 to 5.1 s); that comparison is still to be made.
