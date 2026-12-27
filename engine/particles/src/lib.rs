//! Particle effects: what an effect file holds, editing one, and which particles start when. Moving and drawing them
//! happens on the GPU.

pub mod effect;
mod parse;
pub mod patch;
pub mod sections;
pub mod simulation;
pub mod values;

pub use effect::{Effect, Emitter};
pub use simulation::{Instances, Simulation};
