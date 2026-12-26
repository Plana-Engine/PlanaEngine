Edit-to-test times of this engine and of Bevy on one PC. Removed before this branch becomes a pull request.

Variants: `A` = windows-debug as everybody builds it. `B` = the same plus precompiled headers in every module
(`include(tmp_rust_timing/pch.cmake)` at the end of the root CMakeLists.txt) and `/Od;/Ob0` instead of `/O2;/Ob3`
where PLANA_OPTIMIZE_IN_DEBUG is on. Rust: Bevy e715d2d183c4a01b0d105338288f6facd53ae6e8 with the crates in `bevy/`.
