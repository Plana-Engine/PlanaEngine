use plana_asset::format::MeshEmission;
use plana_asset::mesh::Mesh;
use plana_cooker::glb_writer::GlbWriter;
use plana_core::json_object;

use crate::{ContentFolder, assert_near};

const NITS: f32 = 20.0;

/// 16 x 16 pixels, the right half black.
const HALF_BLACK: &str = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAIAAACQkWg2AAAAFUlEQVR42mP4jwMw4AKjGkY1DF8NAMhlfpCpLgQXAAAAAElFTkSuQmCC";

/// Of a square of 1 square meter that glows red and green on both sides.
fn cook_square(texture: Option<&str>) -> MeshEmission {
    let mut glb = GlbWriter::default();
    let corners = [
        [-0.5, -0.5, 0.0],
        [0.5, -0.5, 0.0],
        [0.5, 0.5, 0.0],
        [-0.5, 0.5, 0.0],
    ];
    let positions = glb.add_floats("VEC3", 4, corners.as_flattened());
    let normals = glb.add_floats("VEC3", 4, &[0.0, 0.0, 1.0].repeat(4));
    let uvs = glb.add_floats("VEC2", 4, &[0.0, 1.0, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0]);
    let indices = glb.add_indices(&[0, 1, 2, 0, 2, 3]);
    let strength = json_object! { "emissiveStrength": NITS };
    let mut material = json_object! {
        "doubleSided": true,
        "emissiveFactor": vec![1.0, 1.0, 0.0],
        "extensions": json_object! { "KHR_materials_emissive_strength": strength },
    };
    if let Some(texture) = texture {
        glb.append("images", json_object! { "uri": texture });
        glb.append("textures", json_object! { "source": 0 });
        material.set("emissiveTexture", json_object! { "index": 0 });
    }
    glb.append("materials", material);
    let attributes = json_object! { "POSITION": positions, "NORMAL": normals, "TEXCOORD_0": uvs };
    let primitive = json_object! { "attributes": attributes, "indices": indices, "material": 0 };
    glb.append("meshes", json_object! { "primitives": vec![primitive] });
    glb.append("nodes", json_object! { "mesh": 0 });
    glb.append("scenes", json_object! { "nodes": vec![0] });
    glb.root.set("scene", 0);

    let folder = ContentFolder::new();
    let model = folder.write("square.glb", glb.finish());
    folder.cook_model(&model, "engine://square");
    let mesh = folder.load::<Mesh>("engine://square/mesh_0");
    mesh.emission.expect("the square glows")
}

#[test]
fn a_mesh_stores_the_light_that_its_textured_surface_gives_off() {
    let plain = cook_square(None);
    assert_near(plain.nits_m2[0], 2.0 * NITS, 1e-3);
    assert_near(plain.nits_m2[1], 2.0 * NITS, 1e-3);
    assert_eq!(plain.nits_m2[2], 0.0);
    assert_near(plain.area_m2, 2.0, 1e-4);

    let half = cook_square(Some(HALF_BLACK));
    assert_near(half.nits_m2[0], NITS, 0.05 * NITS);
    assert_near(half.area_m2, 1.0, 0.05);
}
