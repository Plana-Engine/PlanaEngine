//! Plays the small game that holds what games may import from `plana_world`.

mod game;

use std::rc::Rc;

use plana_core::files::MemoryFiles;
use plana_world::components::{
    ChildOf, MaterialOverride, Mesh, PointLight, Transform, Visibility, VisibilityMode,
};
use plana_world::debug_draw::DebugDraw;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::World;

use crate::Session;
use game::{
    BurntOut, Lantern, LanternGame, LightLanternRequest, MOTH, Moth, Night, NightViewModel,
    Watchman,
};

const MOTH_FILE: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Moth", "components": {"Transform": {}, "Mesh": {}, "Moth": {}}}]}"#;

struct Evening {
    session: Session,
    lantern: EntityId,
    glass: EntityId,
    watchman: EntityId,
}

fn spawn(world: &mut World, name: &str) -> EntityId {
    let entity = world.spawn(name);
    world.insert(entity, Transform::default());
    entity
}

fn start() -> Evening {
    let mut session = Session::new(&LanternGame);
    let files = Rc::new(MemoryFiles::default());
    files.set(MOTH, MOTH_FILE);
    let world = &mut session.world;
    world.prefabs.files = Some(files);

    let lantern = spawn(world, "Lantern");
    world.insert(lantern, PointLight::default());
    world.insert(
        lantern,
        Lantern {
            fuel_sec: 0.05,
            ..Lantern::default()
        },
    );
    let glass = spawn(world, "Glass");
    let parent = Some(link(world, lantern));
    world.insert(glass, ChildOf { parent });
    world.insert(glass, Mesh::default());
    world.insert(glass, MaterialOverride::default());
    world.insert(glass, Visibility::default());
    let watchman = spawn(world, "Watchman");
    world.insert(watchman, Watchman::default());
    Evening {
        session,
        lantern,
        glass,
        watchman,
    }
}

fn link(world: &World, entity: EntityId) -> EntityRef {
    world.entities().make_ref(entity)
}

fn count_moths(world: &World) -> usize {
    world.query::<&Moth>().iter().count()
}

#[test]
fn the_game_that_holds_the_grammar_plays() {
    let Evening {
        mut session,
        lantern,
        glass,
        watchman,
    } = start();
    let request = LightLanternRequest {
        lantern: link(&session.world, lantern),
        watchman: link(&session.world, watchman),
    };
    session.world.send_request(request);
    session.tick();
    let world = &session.world;
    assert!(world.expect::<Lantern>(lantern).lit);
    assert_eq!(world.expect::<PointLight>(lantern).intensity_lm, 800.0);
    assert!(world.expect::<Transform>(watchman).position.z < 0.0);
    let shown = world.view::<NightViewModel>();
    assert_eq!(shown, Some(NightViewModel { burning: 1, lit: 1 }));
    assert!(!world.service::<DebugDraw>().unwrap().lines().is_empty());
    assert_eq!(count_moths(world), 2);

    for _ in 0..10 {
        session.tick();
    }
    let world = &session.world;
    assert!(world.has::<BurntOut>(lantern));
    let night = world.resource::<Night>().unwrap();
    assert_eq!(
        *night,
        Night {
            lit: 1,
            burnt_out: 1
        }
    );
    assert_eq!(
        world.expect::<Visibility>(glass).value,
        VisibilityMode::Hidden
    );
    assert_eq!(count_moths(world), 0);
}
