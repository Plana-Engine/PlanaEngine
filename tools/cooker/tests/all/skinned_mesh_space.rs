use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;
use plana_cooker::glb_writer::GlbWriter;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat3, Mat4, Quat, Vec3};

use crate::{ContentFolder, assert_near};

const KEY: &str = "engine://models/figure";
const TRIANGLE: [Vec3; 3] = [
    Vec3::new(0.0, 0.0, 0.0),
    Vec3::new(1.0, 0.0, 0.0),
    Vec3::new(0.0, 1.0, 0.0),
];

/// A mesh that looks along +Z and whose vertices all follow joint 0 of their skin.
fn add_skinned_mesh(glb: &mut GlbWriter, corners: &[Vec3]) {
    let count = corners.len();
    let positions: Vec<f32> = corners.iter().flat_map(|at| at.to_array()).collect();
    let attributes = json_object! {
        "POSITION": glb.add_floats("VEC3", count, &positions),
        "NORMAL": glb.add_floats("VEC3", count, &[0.0, 0.0, 1.0].repeat(count)),
        "JOINTS_0": glb.add_joints(&vec![[0; 4]; count]),
        "WEIGHTS_0": glb.add_floats("VEC4", count, &[1.0, 0.0, 0.0, 0.0].repeat(count)),
    };
    let primitive = json_object! {"attributes": attributes};
    glb.append("meshes", json_object! {"primitives": vec![primitive]});
}

fn add_skin(glb: &mut GlbWriter, joint_node: u32, inverse_bind: &Mat4) {
    let matrices = glb.add_floats("MAT4", 1, &inverse_bind.to_cols_array());
    let skin = json_object! {"joints": vec![joint_node], "inverseBindMatrices": matrices};
    glb.append("skins", skin);
}

fn cook(mut glb: GlbWriter, nodes: Vec<Json>, scene_nodes: Vec<u32>) -> ContentFolder {
    for node in nodes {
        glb.append("nodes", node);
    }
    glb.append("scenes", json_object! {"nodes": scene_nodes});
    glb.root.set("scene", 0);
    let folder = ContentFolder::new();
    let model = folder.write("figure.glb", glb.finish());
    folder.cook_model(&model, KEY);
    folder
}

/// Positions and normals where the renderer draws the mesh while its skeleton rests.
fn skin_at_rest(folder: &ContentFolder, mesh: &str, skeleton: &str) -> Vec<(Vec3, Vec3)> {
    let mesh = folder.load::<Mesh>(&format!("{KEY}/{mesh}"));
    let skeleton = folder.load::<Skeleton>(&format!("{KEY}/{skeleton}"));
    let globals = skeleton.bind_model_matrices();
    let at_rest = |(vertex, skin): (&plana_asset::format::StaticVertex, &[u16; 4])| {
        let joint = usize::from(skin[0]);
        let to_rest = globals[joint] * skeleton.joints[joint].inverse_bind_matrix;
        let [x, y, z] = vertex.normal;
        (
            to_rest.transform_point3(vertex.position.into()),
            (Mat3::from_mat4(&to_rest) * Vec3::new(x, y, z)).normalize(),
        )
    };
    assert_eq!(mesh.vertices.len(), mesh.skin_vertices.len());
    let joints: Vec<[u16; 4]> = mesh.skin_vertices.iter().map(|skin| skin.joints).collect();
    mesh.vertices.iter().zip(&joints).map(at_rest).collect()
}

/// A glTF model looks along +Z, an engine model along -Z.
fn in_engine_frame(gltf: Vec3) -> Vec3 {
    Vec3::new(-gltf.x, gltf.y, -gltf.z)
}

#[track_caller]
fn assert_at(actual: Vec3, expected: Vec3) {
    let error = (actual - expected).length();
    assert!(error <= 1e-4, "{actual:?} is not {expected:?}");
}

/// The armature scales the stored vertices up or down to the same 1.7 m figure.
#[test]
fn a_skinned_mesh_is_cooked_in_meters_whatever_unit_its_file_uses() {
    let figure = [
        Vec3::new(-0.3, 0.0, 0.0),
        Vec3::new(0.3, 0.0, 0.0),
        Vec3::new(0.0, 1.7, 0.0),
    ];
    for armature_scale in [1.0, 100.0, 0.01] {
        let mut glb = GlbWriter::default();
        add_skinned_mesh(&mut glb, &figure.map(|corner| corner / armature_scale));
        add_skin(&mut glb, 1, &Mat4::IDENTITY);
        let nodes = vec![
            json_object! {"name": "Armature", "scale": vec![armature_scale; 3], "children": vec![1]},
            json_object! {"name": "Bone"},
            json_object! {"name": "Body", "mesh": 0, "skin": 0},
        ];
        let folder = cook(glb, nodes, vec![0, 2]);

        let resting = skin_at_rest(&folder, "mesh_0", "skeleton");
        assert_eq!(resting.len(), figure.len());
        for ((position, normal), stored) in resting.into_iter().zip(figure) {
            assert_at(position, in_engine_frame(stored));
            assert_at(normal, Vec3::new(0.0, 0.0, -1.0));
        }
        // Culling, framing and shadows measure the figure by these.
        let header = folder.load::<Mesh>(&format!("{KEY}/mesh_0")).header;
        assert_near(header.bounds_min[0], -0.3, 1e-5);
        assert_near(header.bounds_max[1], 1.7, 1e-5);
        let radius_m = header.bounding_sphere[3];
        assert!(radius_m > 0.85 && radius_m < 2.0); // skinned meshes leave room for the pose
    }
}

#[test]
fn every_skin_of_a_model_keeps_its_own_inverse_bind_matrices() {
    // The second mesh is stored lying down and a meter lower than the pose the bone holds it in.
    let quarter_turn = Quat::from_axis_angle(Vec3::new(1.0, 0.0, 0.0), std::f32::consts::FRAC_PI_2);
    let stand_up = Mat4::from_scale_rotation_translation(
        Vec3::splat(1.0),
        quarter_turn,
        Vec3::new(0.0, 1.0, 0.0),
    );
    let mut glb = GlbWriter::default();
    add_skinned_mesh(&mut glb, &TRIANGLE);
    add_skinned_mesh(&mut glb, &TRIANGLE);
    add_skin(&mut glb, 0, &Mat4::IDENTITY);
    add_skin(&mut glb, 0, &stand_up);
    let nodes = vec![
        json_object! {"name": "Bone"},
        json_object! {"name": "Body", "mesh": 0, "skin": 0},
        json_object! {"name": "Coat", "mesh": 1, "skin": 1},
    ];
    let folder = cook(glb, nodes, vec![0, 1, 2]);

    let body = skin_at_rest(&folder, "mesh_0", "skeleton_0");
    let coat = skin_at_rest(&folder, "mesh_1", "skeleton_1");
    assert_eq!((body.len(), coat.len()), (3, 3));
    for (index, corner) in TRIANGLE.into_iter().enumerate() {
        assert_at(body[index].0, in_engine_frame(corner));
        assert_at(
            coat[index].0,
            in_engine_frame(stand_up.transform_point3(corner)),
        );
        assert_at(coat[index].1, Vec3::new(0.0, -1.0, 0.0));
    }
}

#[test]
fn a_skin_without_inverse_bind_matrices_uses_identity_ones() {
    let mut glb = GlbWriter::default();
    add_skinned_mesh(&mut glb, &TRIANGLE);
    glb.append("skins", json_object! {"joints": vec![0]});
    let nodes = vec![
        json_object! {"name": "Bone", "translation": vec![0.0, 1.0, 0.0]},
        json_object! {"name": "Body", "mesh": 0, "skin": 0},
    ];
    let folder = cook(glb, nodes, vec![0, 1]);
    let body = skin_at_rest(&folder, "mesh_0", "skeleton");
    assert_eq!(body.len(), 3);
    for ((position, _), corner) in body.into_iter().zip(TRIANGLE) {
        assert_at(position, in_engine_frame(corner + Vec3::new(0.0, 1.0, 0.0)));
    }
}
