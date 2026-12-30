use std::collections::{HashMap, HashSet};
use std::io::Cursor;

use image::{ImageBuffer, ImageFormat, Luma, Rgb};
use plana_asset::format::{LodSlice, SubmeshRecord};
use plana_asset::mesh::Mesh;
use plana_core::json::Json;
use plana_core::math::{Vec2, Vec3};

use crate::{ContentFolder, run_cooker};

const LOWEST_M: f32 = -2.0;
const HIGHEST_M: f32 = 38.0;
const KEY: &str = "engine://hills.terrain.json";
const LAYERS: &str = r#""layers": [
    {"material_asset_path": "engine://grass", "tile_size_m": 1.3},
    {"material_asset_path": "engine://mud", "mud_depth_m": 0.1}
]"#;

/// Ground of 1 m cells whose heights are a function of the place, in meters from its middle.
struct Hills {
    corner_counts: [u32; 2],
    height_m: fn(f32, f32) -> f32,
}

impl Hills {
    fn place(&self, x: u32, z: u32) -> [f32; 2] {
        let [count_x, count_z] = self.corner_counts.map(|count| (count - 1) as f32);
        [x as f32 - 0.5 * count_x, z as f32 - 0.5 * count_z]
    }

    fn cook(&self, more: &str) -> (ContentFolder, u8) {
        let folder = ContentFolder::new();
        let input = folder.write(
            "hills.terrain.json",
            format!(
                r#"{{"cell_size_m": 1.0, "lowest_m": {LOWEST_M}, "highest_m": {HIGHEST_M}, {LAYERS} {more}}}"#
            ),
        );
        let heights = ImageBuffer::from_fn(self.corner_counts[0], self.corner_counts[1], |x, z| {
            let [x, z] = self.place(x, z);
            let share = ((self.height_m)(x, z) - LOWEST_M) / (HIGHEST_M - LOWEST_M);
            Luma([(share * 65535.0).round() as u16])
        });
        folder.write("hills.terrain.heights.png", png_of(&heights));
        folder.write(
            "hills.terrain.layers.png",
            layers_png(self.corner_counts[0], self.corner_counts[1]),
        );
        let cooked = folder.cooked();
        let args = [
            "--input",
            input.to_str().unwrap(),
            "--output",
            cooked.to_str().unwrap(),
            "--prefix",
            KEY,
        ];
        let code = run_cooker(&args);
        (folder, code)
    }
}

const ROLLING: Hills = Hills {
    corner_counts: [65, 129],
    height_m: |x, z| 18.0 + 12.0 * (x * 0.13).sin() * (z * 0.09).cos(),
};

fn png_of<P>(image: &ImageBuffer<P, Vec<P::Subpixel>>) -> Vec<u8>
where
    P: image::Pixel + image::PixelWithColorType,
    [P::Subpixel]: image::EncodableLayout,
{
    let mut png = Cursor::new(Vec::new());
    image.write_to(&mut png, ImageFormat::Png).unwrap();
    png.into_inner()
}

/// The first ground material changes to the second from West to East.
fn layers_png(width: u32, height: u32) -> Vec<u8> {
    png_of(&ImageBuffer::from_fn(width, height, |x, _| {
        let second = (x * 255 / (width - 1)) as u8;
        Rgb([255 - second, second, 0])
    }))
}

struct Part {
    name: String,
    surface: Option<String>,
    mesh: std::sync::Arc<Mesh>,
}

impl Part {
    fn triangles(&self) -> Vec<[Vec3; 3]> {
        let submeshes = self.mesh.submeshes.iter();
        let finest = submeshes.flat_map(|submesh| self.triangles_of(submesh, &submesh.lods[0]));
        finest.collect()
    }
    fn triangles_of(&self, submesh: &SubmeshRecord, lod: &LodSlice) -> Vec<[Vec3; 3]> {
        let first = lod.first_index as usize;
        let indices = &self.mesh.indices[first..first + lod.index_count as usize];
        let corner = |index: u32| {
            self.mesh.vertices[(submesh.base_vertex + index) as usize]
                .position
                .into()
        };
        let triangles = indices.as_chunks::<3>().0.iter();
        triangles.map(|corners| corners.map(corner)).collect()
    }
}

fn parts_of(folder: &ContentFolder) -> Vec<Part> {
    let manifest = folder.manifest();
    let Json::Array(nodes) = &manifest["models"][KEY]["nodes"] else {
        panic!("a terrain is a model");
    };
    let text = |json: &Json| match json {
        Json::String(text) => Some(text.clone()),
        _ => None,
    };
    let parts = nodes.iter().map(|node| Part {
        name: text(&node["name"]).unwrap(),
        surface: text(&node["surface"]),
        mesh: folder.load::<Mesh>(&text(&node["mesh"]).unwrap()),
    });
    parts.collect()
}

fn ground_of(parts: &[Part]) -> Vec<[Vec3; 3]> {
    let ground = parts.iter().filter(|part| part.name.starts_with("tile_"));
    ground.flat_map(Part::triangles).collect()
}

fn roads_of(parts: &[Part]) -> Vec<[Vec3; 3]> {
    let roads = parts.iter().filter(|part| part.name.starts_with("road_"));
    roads.flat_map(Part::triangles).collect()
}

/// The heights at which a vertical line goes through triangles, from low to high.
fn heights_at(triangles: &[[Vec3; 3]], at: Vec2) -> Vec<f32> {
    let mut heights = Vec::new();
    for [a, b, c] in triangles {
        let flat = |v: &Vec3| Vec2::new(v.x, v.z);
        let (ab, ac) = (flat(b) - flat(a), flat(c) - flat(a));
        let area = ab.perp_dot(ac);
        if area.abs() < 1e-9 {
            continue;
        }
        let to = at - flat(a);
        let (v, w) = (to.perp_dot(ac) / area, ab.perp_dot(to) / area);
        if v >= 0.0 && w >= 0.0 && v + w <= 1.0 {
            heights.push(a.y + v * (b.y - a.y) + w * (c.y - a.y));
        }
    }
    heights.sort_by(f32::total_cmp);
    heights
}

fn bits_of(place: Vec3) -> [u32; 3] {
    place.to_array().map(f32::to_bits)
}

/// Every edge has a triangle on both sides, except round the outside of the ground.
fn assert_has_no_gaps(ground: &[[Vec3; 3]], half_size_m: Vec2) {
    let mut edges: HashMap<_, i32> = HashMap::new();
    for corners in ground {
        for side in 0..3 {
            let (a, b) = (corners[side], corners[(side + 1) % 3]);
            *edges.entry((bits_of(a), bits_of(b))).or_default() += 1;
            *edges.entry((bits_of(b), bits_of(a))).or_default() -= 1;
        }
    }
    for ((a, b), count) in edges {
        let is_outside = [a, b].into_iter().all(|v| {
            let [x, _, z] = v.map(f32::from_bits);
            x.abs() >= half_size_m.x || z.abs() >= half_size_m.y
        });
        let place = a.map(f32::from_bits);
        assert!(count == 0 || is_outside, "a gap at {place:?}");
    }
}

#[test]
fn a_cooked_terrain_keeps_the_heights_and_layers_of_its_images() {
    let (folder, code) = ROLLING.cook("");
    assert_eq!(code, 0);
    let parts = parts_of(&folder);
    assert_eq!(parts.len(), 4, "tiles of 64 m that begin at the middle");
    let ground = ground_of(&parts);
    assert_has_no_gaps(&ground, Vec2::new(32.0, 64.0));
    for z in (0..129).step_by(3) {
        for x in (0..65).step_by(3) {
            let [x, z] = ROLLING.place(x, z);
            let found = heights_at(&ground, Vec2::new(x, z));
            let wanted = (ROLLING.height_m)(x, z);
            let slope = Vec2::new(
                (ROLLING.height_m)(x + 0.1, z) - wanted,
                (ROLLING.height_m)(x, z + 0.1) - wanted,
            ) / 0.1;
            let away_m = (found[0] - wanted).abs() / (1.0 + slope.length_squared()).sqrt();
            assert!(away_m < 0.04, "{found:?} {wanted}");
            assert!(found[found.len() - 1] - found[0] < 1e-3);
        }
    }
    for part in &parts {
        for (vertex, extra) in part.mesh.vertices.iter().zip(&part.mesh.extra_vertices) {
            let second = (vertex.position[0] + 32.0) / 64.0;
            let [first_share, second_share, ..] = extra
                .color0_rgba8
                .to_le_bytes()
                .map(|byte| f32::from(byte) / 255.0);
            assert!((second_share - second).abs() < 0.02);
            assert!((first_share + second_share - 1.0).abs() < 0.01);
            assert!((extra.uv1[0] - 0.1 * second_share).abs() < 0.001);
            assert!((extra.uv1[1] - second_share).abs() < 0.01);
        }
    }
}

#[test]
fn every_level_of_a_tile_covers_it_and_stays_within_its_stated_error() {
    let (folder, code) = ROLLING.cook("");
    assert_eq!(code, 0);
    let parts = parts_of(&folder);
    let ground = ground_of(&parts);
    let mut whole_m2 = 0.0;
    for part in &parts {
        let [submesh] = &part.mesh.submeshes[..] else {
            panic!("one submesh");
        };
        let sides = Vec3::from(submesh.bounds_max) - Vec3::from(submesh.bounds_min);
        let own_corners: HashSet<_> = part
            .triangles()
            .into_iter()
            .flatten()
            .map(bits_of)
            .collect();
        let mut areas_m2 = Vec::new();
        let mut last_error_m = -1.0;
        for lod in &submesh.lods[..submesh.lod_count as usize] {
            let error_m = lod.simplify_error_relative * sides.max_element();
            let (mut area_m2, mut furthest_m) = (0.0_f32, 0.0_f32);
            for corners in part.triangles_of(submesh, lod) {
                if corners
                    .iter()
                    .any(|corner| !own_corners.contains(&bits_of(*corner)))
                {
                    continue; // hides the gap beside a neighbor
                }
                let [a, b, c] = corners;
                let from_above_m2 = 0.5 * (b - a).cross(c - a).y;
                assert!(from_above_m2 >= -1e-3, "{from_above_m2}");
                area_m2 += from_above_m2;
                let middle = (a + b + c) / 3.0;
                let height_m = heights_at(&ground, Vec2::new(middle.x, middle.z))[0];
                furthest_m = furthest_m.max((height_m - middle.y).abs());
            }
            areas_m2.push(area_m2);
            // The error counts at a right angle to the slopes, which are up to 45 degrees steep.
            let most_m = 2.0 * error_m + 0.02;
            assert!(furthest_m <= most_m, "{furthest_m} {error_m}");
            assert!(error_m > last_error_m);
            last_error_m = error_m;
        }
        assert!(areas_m2.len() > 2);
        assert!(
            areas_m2
                .iter()
                .all(|area_m2| (area_m2 - areas_m2[0]).abs() < 0.2),
            "{areas_m2:?}"
        );
        whole_m2 += areas_m2[0];
    }
    assert!((whole_m2 - 64.0 * 128.0).abs() < 1.0, "{whole_m2}");
}

#[test]
fn a_cave_and_an_overhang_are_part_of_the_ground() {
    let hill = Hills {
        corner_counts: [129, 129],
        height_m: |x, z| 2.0 + 28.0 * (-(x * x + z * z) / 900.0).exp(),
    };
    let (folder, code) = hill.cook(
        r#", "shapes": [
            {"change": "Dig", "points": [
                {"position_m": [-50, 6, 0], "radius_m": 4}, {"position_m": [50, 6, 0], "radius_m": 4}
            ], "layer": 1},
            {"change": "Fill", "points": [
                {"position_m": [0, 28, 0], "radius_m": 4}, {"position_m": [0, 30, 24], "radius_m": 3}
            ]}
        ]"#,
    );
    assert_eq!(code, 0);
    let ground = ground_of(&parts_of(&folder));
    assert_has_no_gaps(&ground, Vec2::splat(64.0));
    let through_the_cave = heights_at(&ground, Vec2::new(0.3, -8.2));
    assert_eq!(through_the_cave.len(), 1, "the cave is at z = 0");
    let in_the_cave = heights_at(&ground, Vec2::new(10.3, 0.2));
    assert_eq!(in_the_cave.len(), 3, "{in_the_cave:?}");
    assert!((in_the_cave[0] - 2.0).abs() < 0.3 && (in_the_cave[1] - 10.0).abs() < 0.3);
    let under_the_rock = heights_at(&ground, Vec2::new(0.2, 24.3));
    assert_eq!(under_the_rock.len(), 3, "{under_the_rock:?}");
    assert!((under_the_rock[1] - 27.0).abs() < 0.3 && (under_the_rock[2] - 33.0).abs() < 0.3);
}

const TWO_ROADS: &str = r#", "roads": [
    {"material_asset_path": "engine://asphalt", "width_m": 8, "points": [
        {"position_xz_m": [-120, 10]}, {"position_xz_m": [-40, -10]}, {"position_xz_m": [30, 0]},
        {"position_xz_m": [120, 20]}
    ]},
    {"material_asset_path": "engine://gravel", "surface": "Gravel", "width_m": 5, "points": [
        {"position_xz_m": [-40, -10]}, {"position_xz_m": [-60, 70]}, {"position_xz_m": [-20, 120]}
    ]}
]"#;

/// The road is above the ground everywhere, and never far above it at its edges.
fn assert_lies_on(roads: &[[Vec3; 3]], ground: &[[Vec3; 3]], half_size_m: f32) {
    for corners in roads {
        let middle = (corners[0] + corners[1] + corners[2]) / 3.0;
        let at = Vec2::new(middle.x, middle.z);
        if at.abs().max_element() > half_size_m - 1.0 {
            continue;
        }
        let below = heights_at(ground, at);
        let nearest = below.iter().map(|height| middle.y - height);
        let nearest = nearest.min_by(|a, b| a.abs().total_cmp(&b.abs())).unwrap();
        let slope = (corners[1] - corners[0]).cross(corners[2] - corners[0]);
        assert!(slope.y > 0.0, "a triangle upside down at {middle}");
        // The outer strip goes into the ground.
        let is_flat = slope.normalize().y > 0.9;
        assert!(
            !is_flat || (nearest > 0.02 && nearest < 0.3),
            "{nearest} m over the ground at {middle}"
        );
    }
}

#[test]
fn roads_lie_on_the_ground_and_meet() {
    let hills = Hills {
        corner_counts: [257, 257],
        height_m: |x, z| 18.0 + 6.0 * (x * 0.03).sin() * (z * 0.04).cos() + 0.5 * (x * 0.4).sin(),
    };
    let (folder, code) = hills.cook(TWO_ROADS);
    assert_eq!(code, 0);
    let parts = parts_of(&folder);
    let ground = ground_of(&parts);
    assert_has_no_gaps(&ground, Vec2::splat(128.0));
    let surfaces: Vec<_> = parts
        .iter()
        .filter_map(|part| part.surface.as_deref())
        .collect();
    assert!(surfaces.contains(&"Asphalt") && surfaces.contains(&"Gravel"));
    let roads = roads_of(&parts);
    assert_lies_on(&roads, &ground, 128.0);
    // The two roads and the place where they meet cover each spot once.
    for step in 0..400 {
        let around = Vec2::from_angle(step as f32) * (step as f32 * 0.05);
        let found = heights_at(&roads, Vec2::new(-40.013, -10.017) + around);
        let is_one = found
            .last()
            .zip(found.first())
            .is_none_or(|(a, b)| a - b < 0.02);
        assert!(is_one, "{found:?} at {around}");
    }
    assert_eq!(heights_at(&roads, Vec2::new(-40.0, -9.9)).len(), 1);
}

#[test]
fn a_road_with_given_heights_runs_through_a_hill() {
    let hill = Hills {
        corner_counts: [257, 257],
        height_m: |x, z| 4.0 + 32.0 * (-(x * x + z * z) / 1800.0).exp(),
    };
    let (folder, code) = hill.cook(
        r#", "roads": [
            {"material_asset_path": "engine://asphalt", "tunnel_layer": 1, "points": [
                {"position_xz_m": [-120, 4], "height_m": 5}, {"position_xz_m": [120, 4], "height_m": 7}
            ]},
            {"material_asset_path": "engine://asphalt", "points": [
                {"position_xz_m": [3, -120]}, {"position_xz_m": [3, 120]}
            ]}
        ]"#,
    );
    assert_eq!(code, 0, "one road crosses the other in a tunnel");
    let parts = parts_of(&folder);
    let ground = ground_of(&parts);
    assert_has_no_gaps(&ground, Vec2::splat(128.0));
    assert_lies_on(&roads_of(&parts), &ground, 128.0);
    // Nobody drives into the ground, in the tunnel or before it.
    for x in -119..119 {
        let road_m = 6.0 + x as f32 / 120.0;
        for z in [0.6, 4.0, 7.4] {
            let heights = heights_at(&ground, Vec2::new(x as f32 + 0.3, z));
            let above = heights.iter().find(|height| **height > road_m);
            let is_free = above.is_none_or(|above| above - road_m > 3.0);
            assert!(is_free, "{heights:?} at {x}, {z}, road at {road_m}");
        }
    }
    let inside = heights_at(&ground, Vec2::new(0.3, 4.17));
    assert_eq!(inside.len(), 3, "the hill is still there: {inside:?}");
}

#[test]
fn descriptions_that_make_no_ground_are_refused() {
    assert_ne!(ROLLING.cook(r#", "roads": [{"points": []}]"#).1, 0);
    let beside = r#", "roads": [{"material_asset_path": "engine://a", "points": [
        {"position_xz_m": [0, 0]}, {"position_xz_m": [50, 0]}]}]"#;
    assert_ne!(ROLLING.cook(beside).1, 0);
    let crossing = r#", "roads": [
        {"material_asset_path": "engine://a", "points": [
            {"position_xz_m": [-20, 0]}, {"position_xz_m": [20, 0]}]},
        {"material_asset_path": "engine://a", "points": [
            {"position_xz_m": [0, -20]}, {"position_xz_m": [0, 20]}]}]"#;
    assert_ne!(ROLLING.cook(crossing).1, 0);
    let no_such_layer = r#", "shapes": [{"change": "Dig", "layer": 2, "points": [
        {"position_m": [0, 0, 0], "radius_m": 4}]}]"#;
    assert_ne!(ROLLING.cook(no_such_layer).1, 0);
}

#[test]
fn images_that_do_not_make_a_terrain_are_refused() {
    let cook_with = |name: &str, png: Vec<u8>| {
        let (folder, code) = ROLLING.cook("");
        assert_eq!(code, 0);
        folder.write(name, png);
        let input = folder.path("hills.terrain.json");
        let cooked = folder.cooked();
        run_cooker(&[
            "--input",
            input.to_str().unwrap(),
            "--output",
            cooked.to_str().unwrap(),
        ])
    };
    let with_8_bits = layers_png(65, 129);
    assert_ne!(cook_with("hills.terrain.heights.png", with_8_bits), 0);
    let of_another_size = layers_png(129, 65);
    assert_ne!(cook_with("hills.terrain.layers.png", of_another_size), 0);
}
