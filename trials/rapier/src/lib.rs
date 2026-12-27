//! Trial: does Rapier carry what the engine does with Jolt? The findings are in README.md.

#[cfg(feature = "f32")]
pub use rapier3d as rapier;
#[cfg(all(feature = "f64", not(feature = "f32")))]
pub use rapier3d_f64 as rapier;

pub mod character;
pub mod cloth;
pub mod humanoid;
pub mod parallel;
pub mod quality;
pub mod ragdoll;
pub mod replay;
pub mod starts;
pub mod terrain;
pub mod water;
