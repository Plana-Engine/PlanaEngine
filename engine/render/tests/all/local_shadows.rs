use plana_core::math::{Vec2, WorldPosition};
use plana_render::local_lights::LightOrder;
use plana_render::local_shadow_atlas::{ShadowCandidate, ShadowTile, append_shadow_tiles};
use plana_render::scene::{LocalLight, LocalLightShape, SpotLight};

const ATLAS: u32 = 2048;

fn spot(light: u32, priority: f32) -> ShadowCandidate {
    ShadowCandidate {
        light,
        priority,
        needs_cube: false,
    }
}

fn point(light: u32, priority: f32) -> ShadowCandidate {
    ShadowCandidate {
        needs_cube: true,
        ..spot(light, priority)
    }
}

fn tiles_of(
    candidates: &[ShadowCandidate],
    max_lights: u32,
    max_tiles: usize,
    atlas: u32,
) -> Vec<ShadowTile> {
    let mut tiles = Vec::new();
    append_shadow_tiles(&mut tiles, candidates, max_lights, max_tiles, atlas);
    tiles
}

fn assert_apart(tiles: &[ShadowTile]) {
    for (index, a) in tiles.iter().enumerate() {
        assert!(a.x + a.size <= ATLAS && a.y + a.size <= ATLAS, "{a:?}");
        assert!(a.x % a.size == 0 && a.y % a.size == 0, "{a:?}");
        for b in &tiles[index + 1..] {
            let apart = a.x + a.size <= b.x
                || b.x + b.size <= a.x
                || a.y + a.size <= b.y
                || b.y + b.size <= a.y;
            assert!(apart, "{a:?} {b:?}");
        }
    }
}

#[test]
fn tiles_follow_the_priority_and_never_overlap() {
    for (priority, size) in [(3.0, 512), (1.0, 256), (0.1, 128)] {
        assert_eq!(spot(0, priority).tile_size(ATLAS), size);
    }
    let priorities = [0.2, 2.0, 0.9, 2.0, 0.6, 5.0, 0.05, 1.7, 0.01];
    let candidates: Vec<_> = (0..).zip(priorities).map(|(i, p)| spot(i, p)).collect();
    let tiles = tiles_of(&candidates, 8, 32, ATLAS);
    let lights: Vec<_> = tiles.iter().map(|tile| tile.light).collect();
    assert_eq!(lights, [5, 1, 3, 7, 2, 4, 0, 6]);
    assert_apart(&tiles);

    assert_eq!(tiles_of(&candidates, 0, 32, ATLAS), []);
    let small = tiles_of(&candidates, 2, 32, 1024);
    assert_eq!(small.len(), 2);
    assert_eq!(small[0].size, 256);
}

#[test]
fn a_light_to_all_sides_gets_six_tiles_of_half_the_side() {
    assert_eq!(point(0, 2.0).tile_size(ATLAS), 256);
    assert_eq!(point(0, 0.1).tile_size(ATLAS), 128);

    let candidates = [point(0, 2.0), spot(1, 2.0), point(2, 0.1)];
    let tiles = tiles_of(&candidates, 8, 32, ATLAS);
    let found: Vec<_> = tiles.iter().map(|t| (t.light, t.face, t.size)).collect();
    let mut expected = vec![(1, 0, 512)];
    expected.extend((0..6).map(|face| (0, face, 256)));
    expected.extend((0..6).map(|face| (2, face, 128)));
    assert_eq!(found, expected);
    assert_apart(&tiles);

    let few_tiles = tiles_of(&candidates, 8, 10, ATLAS);
    assert_eq!(few_tiles.len(), 7);
    assert_eq!(few_tiles[6].light, 0);
    assert_eq!(tiles_of(&candidates, 2, 32, ATLAS).len(), 7);
}

#[test]
fn more_tiles_go_behind_those_that_are_there() {
    let mut tiles = tiles_of(&[spot(0, 2.0), spot(1, 0.1)], 8, 32, ATLAS);
    let before = tiles.clone();
    append_shadow_tiles(&mut tiles, &[point(2, -0.5)], 8, 32, ATLAS);
    assert_eq!(tiles[..2], before);
    assert_eq!(tiles.len(), 8);
    assert_apart(&tiles);
}

#[test]
fn local_lights_are_stored_by_kind() {
    let rect = || LocalLightShape::Rect {
        half_size_m: Vec2::splat(0.5),
        two_sided: false,
    };
    let light = |shape, source_area_m2| LocalLight {
        source_area_m2,
        ..LocalLight::new(shape, WorldPosition::default())
    };
    let lights = [
        light(rect(), 0.5),
        light(LocalLightShape::Point, 0.1),
        light(LocalLightShape::Spot(SpotLight::default()), 0.0),
        light(rect(), 0.0),
        light(LocalLightShape::Point, 0.0),
    ];
    let order = LightOrder::new(&lights);
    assert_eq!(order.sorted, [2, 4, 1, 0, 3]);
    assert_eq!(order.places, [3, 2, 0, 4, 1]);
    assert_eq!((order.first_with_source, order.first_rect), (2, 3));

    let without_rects = LightOrder::new(&lights[1..3]);
    assert_eq!(without_rects.first_rect, 2);
    assert_eq!(LightOrder::new(&[]), LightOrder::default());
}
