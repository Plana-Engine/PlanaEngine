use plana_core::math::{Vec2, wrap_signed_rad, yaw_rad_of_xz};

use super::MotionDatabase;

/// How a clip moves the character that plays it, to tell which situations it fits.
#[derive(Clone, Copy, Debug)]
pub struct ClipMove {
    pub duration_sec: f32,
    pub start: ClipGait,
    pub end: ClipGait,
    pub top_speed_mps: f32,
    /// From its first to its last moment, to the left.
    pub turn_rad: f32,
}

/// How the character goes at one moment of a clip.
#[derive(Clone, Copy, Debug)]
pub struct ClipGait {
    pub speed_mps: f32,
    /// To the left of where the character faces. None: it stands.
    pub way_rad: Option<f32>,
}

impl MotionDatabase {
    pub fn clip_move(&self, clip: usize) -> ClipMove {
        let duration_sec = self.duration_sec(clip);
        let samples = 0..self.roots[clip].len();
        let gaits = samples.map(|sample| self.gait_at(clip, sample as f32 / self.sample_rate_hz));
        ClipMove {
            duration_sec,
            start: self.gait_at(clip, 0.0),
            end: self.gait_at(clip, duration_sec),
            top_speed_mps: gaits.map(|gait| gait.speed_mps).fold(0.0, f32::max),
            turn_rad: self.root_at(clip, duration_sec).yaw_rad - self.root_at(clip, 0.0).yaw_rad,
        }
    }

    /// Over a short stretch that lies inside the clip.
    fn gait_at(&self, clip: usize, time_sec: f32) -> ClipGait {
        const STRETCH_SEC: f32 = 0.2;
        const STANDING_MPS: f32 = 0.3;
        let stretch_sec = STRETCH_SEC.min(self.duration_sec(clip));
        let from_sec = time_sec.min(self.duration_sec(clip) - stretch_sec);
        let from = self.root_at(clip, from_sec);
        let to = self.root_at(clip, from_sec + stretch_sec);
        let moved_m = to.position_m - from.position_m;
        let moved_m = Vec2::new(moved_m.x, moved_m.z);
        let speed_mps = moved_m.length() / stretch_sec.max(1e-3);
        let faces_rad = f32::midpoint(from.yaw_rad, to.yaw_rad);
        ClipGait {
            speed_mps,
            way_rad: (speed_mps > STANDING_MPS)
                .then(|| wrap_signed_rad(yaw_rad_of_xz(moved_m) - faces_rad)),
        }
    }
}
