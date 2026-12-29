//! The magic level.

use plana_core::string_id::StringId;
use plana_gameplay::ui::UiActionRequest;
use showcase::magic_showcase::film_shots::FilmLoop;
use showcase::magic_showcase::spell_cast::SpellBolt;
use showcase::magic_showcase::timed_effects::BreakAway;

use crate::Level;

#[derive(Debug, PartialEq)]
struct Film {
    held_pieces: usize,
    loose_pieces: usize,
    bolts: usize,
}

impl Film {
    fn read(level: &Level) -> Self {
        let pieces = level.world.query::<&BreakAway>();
        let loose_pieces = pieces.iter().filter(|piece| piece.loose).count();
        Self {
            held_pieces: pieces.iter().count() - loose_pieces,
            loose_pieces,
            bolts: level.world.query::<&SpellBolt>().iter().count(),
        }
    }

    fn run_until(level: &mut Level, film_sec: f32) -> Self {
        while level.only::<FilmLoop>().age_sec < film_sec {
            level.ticks(1);
        }
        Self::read(level)
    }
}

#[test]
fn the_bolt_breaks_the_statue_and_the_film_starts_over_until_the_player_quits() {
    let mut level = Level::start("magic");
    let whole = Film::run_until(&mut level, 4.0);
    assert!(whole.held_pieces > 0);
    assert_eq!((whole.loose_pieces, whole.bolts), (0, 0));
    assert_eq!(Film::run_until(&mut level, 4.8).bolts, 1);
    let broken = Film::run_until(&mut level, 7.0);
    let all_loose = Film {
        held_pieces: 0,
        loose_pieces: whole.held_pieces,
        bolts: 0,
    };
    assert_eq!(broken, all_loose);
    assert_eq!(Film::run_until(&mut level, 11.0), all_loose);

    Film::run_until(&mut level, 11.6);
    level.ticks(10);
    assert!(level.only::<FilmLoop>().age_sec < 1.0);
    assert_eq!(Film::read(&level).held_pieces, whole.held_pieces);

    assert!(!level.platform().should_quit());
    level.check_open_screens().unwrap();
    level.world.send_request(UiActionRequest {
        action: StringId::new("showcase.quit"),
        ..UiActionRequest::default()
    });
    level.step_frames(1).expect("a tick runs");
    assert!(level.platform().should_quit());
}
