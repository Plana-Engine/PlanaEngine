//! The destruction level.

use plana_core::input::{InputFrame, KeyCode, Keys};
use plana_core::math::Vec2;
use plana_physics::breakable::BreakableRuntime;
use plana_playtest::Held;
use plana_render_extract::ParticleInstances;
use plana_world::entity::EntityId;
use showcase::destruction_showcase::iron_balls::IronBall;

use crate::Level;

impl Level {
    /// Clicks at a point of the picture, which is 1280 x 720.
    fn throw_at(&mut self, pointer: Vec2) {
        for is_down in [true, false] {
            let mut keys = Keys::default();
            if is_down {
                keys.down.insert(KeyCode::MouseLeft);
                keys.pressed.insert(KeyCode::MouseLeft);
            } else {
                keys.released.insert(KeyCode::MouseLeft);
            }
            self.platform().inject_input(InputFrame {
                pointer_position: Some(pointer),
                keys,
                injected: true,
                ..InputFrame::default()
            });
            self.step_frames(1).expect("a tick runs");
        }
    }

    fn loose_pieces(&self, name: &str) -> usize {
        let runtime = self.get::<BreakableRuntime>(self.named(name));
        runtime.loose_pieces.len()
    }

    fn has_dust(&self, name: &str) -> bool {
        let playing = self.world.resource::<ParticleInstances>().unwrap();
        let dust = format!("engine://particles/break_{name}.particle.json");
        let mut effects = playing.by_entity.values();
        effects.any(|one| one.effect_path.as_deref() == Some(dust.as_str()))
    }
}

#[test]
fn an_iron_ball_goes_through_what_it_hits_and_the_level_can_start_over() {
    let mut level = Level::start("destruction");
    level.check_open_screens().unwrap();
    for (name, dust, at) in [
        ("Wall", "stone", Vec2::new(600.0, 340.0)),
        ("Column", "stone", Vec2::new(243.0, 250.0)),
        ("WindowPane", "glass", Vec2::new(1100.0, 400.0)),
    ] {
        assert_eq!(level.loose_pieces(name), 0, "{name}");
        level.throw_at(at);
        level.ticks(24);
        assert!(level.loose_pieces(name) > 0, "{name}");
        assert!(level.has_dust(dust), "{name}");
        // The barrier, on the other side of the ball's way, is as it was.
        assert_eq!(level.loose_pieces("Barrier"), 0);
    }
    let balls = level.world.query::<(EntityId, &IronBall)>();
    let behind_the_wall = |entity| level.position(entity).z > 1.5;
    assert!(balls.iter().any(|(entity, _)| behind_the_wall(entity)));

    level.hold_for_frame(Held {
        keys: &[KeyCode::KeyR],
        ..Held::NOTHING
    });
    level.ticks(3);
    for name in ["Wall", "Column", "WindowPane"] {
        assert_eq!(level.loose_pieces(name), 0, "{name}");
    }
}
