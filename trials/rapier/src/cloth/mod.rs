//! Coats and skirts: what the engine's cloth does on Jolt, once on Rapier's soft bodies and once in a solver of our own.

pub mod drape;
pub mod own;
pub mod quality;
pub mod recording;
pub mod soft_body;

pub use crate::rapier::glamx::{Mat3, Mat4, Quat, Vec3};
