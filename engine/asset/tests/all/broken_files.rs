//! What a cooked file with wrong content says when it is read.

use bytemuck::{bytes_of, cast_slice};
use plana_asset::animation::AnimationClip;
use plana_asset::format::{
    AnimationChannelRecord, AnimationHeader, AssetKind, Chunk, ClothVertex, MorphDelta,
    MorphTargetRecord, SkeletonHeader, SkeletonJointRecord, TextureHeader, chunk, vertex_flag,
};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;
use plana_asset::texture::Texture;

use crate::{TEXTURE_HEADER, TestMesh, assert_fails, container};

#[test]
fn a_broken_mesh() {
    Mesh::read("", &TestMesh::new(1).cook()).unwrap();
    let without_indices = container(AssetKind::Mesh, &TestMesh::new(1).chunks()[..3]);
    assert_fails(Mesh::read("", &without_indices), "chunk 'IDX0' is missing");
    let short_header = container(AssetKind::Mesh, &[Chunk::new(chunk::MESH_HEADER, &[0; 4])]);
    assert_fails(Mesh::read("", &short_header), "is shorter than its header");

    let changes: [(&str, fn(&mut TestMesh)); 6] = [
        ("not 4 entries", |mesh| mesh.header.total_vertex_count = 4),
        ("the mesh bounds are not finite", |mesh| {
            mesh.header.bounding_sphere[3] = f32::INFINITY;
        }),
        ("a submesh has a bad LOD count", |mesh| {
            mesh.submesh.lod_count = 0;
        }),
        ("submesh LOD 0 has a bad index range", |mesh| {
            mesh.submesh.lods[0].index_count = 2;
        }),
        ("morph target count is not 1..512", |mesh| {
            mesh.header.vertex_flags = vertex_flag::HAS_MORPH_TARGETS;
        }),
        ("index", |mesh| mesh.indices[2] = 99),
    ];
    for (expected, change) in changes {
        let mut mesh = TestMesh::new(1);
        change(&mut mesh);
        assert_fails(Mesh::read("", &mesh.cook()), expected);
    }

    let mut mesh = TestMesh::new(1);
    mesh.header.vertex_flags = vertex_flag::HAS_MORPH_TARGETS;
    mesh.header.morph_target_count = 1;
    let target = MorphTargetRecord {
        default_weight: f32::NAN,
        ..MorphTargetRecord::default()
    };
    let deltas = [MorphDelta::default(); 3];
    let mut chunks = mesh.chunks();
    chunks.push(Chunk::new(chunk::MORPH_TARGET_TABLE, bytes_of(&target)));
    chunks.push(Chunk::new(chunk::VERTEX_MORPH, cast_slice(&deltas)));
    assert_fails(
        Mesh::read("", &container(AssetKind::Mesh, &chunks)),
        "a morph target weight or delta is not finite",
    );
}

#[test]
fn a_broken_texture_or_material() {
    let header = TEXTURE_HEADER;
    let read = |header: &TextureHeader, mip: Option<Chunk>| {
        let mut chunks = vec![Chunk::new(chunk::TEXTURE_HEADER, bytes_of(header))];
        chunks.extend(mip);
        Texture::read("", &container(AssetKind::Texture, &chunks))
    };
    let mip = |level: u32| Chunk {
        param0: level,
        param1: 4 | 4 << 16,
        ..Chunk::new(chunk::TEXTURE_MIP, &[0; 64])
    };
    read(&header, Some(mip(0))).unwrap();
    assert_fails(read(&header, None), "the texture has no mip chunks");
    let no_width = TextureHeader { width: 0, ..header };
    assert_fails(
        read(&no_width, None),
        "the texture size, mip count or layer count is out of range",
    );
    let two_levels = TextureHeader {
        mip_levels: 2,
        ..header
    };
    assert_fails(read(&two_levels, Some(mip(99))), "mip");

    let short = container(
        AssetKind::Material,
        &[Chunk::new(chunk::MATERIAL_HEADER, &[0; 8])],
    );
    assert_fails(
        Material::read("", &short),
        "chunk 'MTHD' is shorter than its header",
    );
}

const ROOT_JOINT: SkeletonJointRecord = SkeletonJointRecord {
    parent_index: -1,
    name_offset: 0,
    name_length: 0,
    reserved: 0,
    bind_translation: [0.0; 3],
    padding0: 0.0,
    bind_rotation_xyzw: [0.0, 0.0, 0.0, 1.0],
    bind_scale: [1.0; 3],
    padding1: 0.0,
    inverse_bind_column_major: [
        1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0,
    ],
};

#[test]
fn a_broken_skeleton() {
    let read = |joints: &[SkeletonJointRecord], more: Option<Chunk>| {
        let header = SkeletonHeader {
            joint_count: joints.len() as u32,
            ..SkeletonHeader::default()
        };
        let mut chunks = vec![
            Chunk::new(chunk::SKELETON_HEADER, bytes_of(&header)),
            Chunk::new(chunk::SKELETON_JOINTS, cast_slice(joints)),
        ];
        chunks.extend(more);
        Skeleton::read("", &container(AssetKind::Skeleton, &chunks))
    };
    let child_of = |parent_index| SkeletonJointRecord {
        parent_index,
        ..ROOT_JOINT
    };
    read(&[ROOT_JOINT], None).unwrap();
    assert_fails(read(&[child_of(0)], None), "joint 0 has parent 0");
    assert_fails(
        read(&[child_of(1), ROOT_JOINT], None),
        "joint 0 has parent 1",
    );
    let mut bad_pose = ROOT_JOINT;
    bad_pose.bind_scale[1] = f32::NAN;
    assert_fails(
        read(&[bad_pose], None),
        "joint 0 has a bind pose that is not finite",
    );
    let rig = Chunk::new(chunk::SKELETON_MMD_RIG, b"not rig json");
    assert!(read(&[ROOT_JOINT], Some(rig)).is_err());

    let mut vertex = ClothVertex::default();
    vertex.skin.joints[0] = 1;
    let vertices = Chunk::new(chunk::CLOTH_VERTICES, bytes_of(&vertex));
    assert_fails(
        read(&[ROOT_JOINT], Some(vertices)),
        "a cloth point names a joint past the skeleton",
    );
    let triangle = Chunk::new(chunk::CLOTH_TRIANGLES, bytes_of(&[0_u32; 3]));
    assert_fails(
        read(&[ROOT_JOINT], Some(triangle)),
        "a cloth triangle names a vertex past the cloth",
    );
}

struct TestClip {
    header: AnimationHeader,
    channel: AnimationChannelRecord,
    times: Vec<f32>,
    cuts: Vec<f32>,
}

#[test]
fn a_broken_animation() {
    let read = |change: fn(&mut TestClip)| {
        let mut clip = TestClip {
            header: AnimationHeader {
                duration_sec: 1.0,
                channel_count: 1,
                total_time_float_count: 2,
                total_value_float_count: 6,
            },
            channel: AnimationChannelRecord {
                sample_count: 2,
                value_arity: 3,
                ..AnimationChannelRecord::default()
            },
            times: vec![0.0, 1.0],
            cuts: Vec::new(),
        };
        change(&mut clip);
        let chunks = [
            Chunk::new(chunk::ANIMATION_HEADER, bytes_of(&clip.header)),
            Chunk::new(chunk::ANIMATION_CHANNELS, bytemuck::bytes_of(&clip.channel)),
            Chunk::new(chunk::ANIMATION_TIMES, cast_slice(&clip.times)),
            Chunk::new(chunk::ANIMATION_VALUES, &[0; 24]),
            Chunk::new(chunk::ANIMATION_CUTS, cast_slice(&clip.cuts)),
        ];
        AnimationClip::read("", &container(AssetKind::Animation, &chunks))
    };
    read(|_| {}).unwrap();
    assert_fails(
        read(|clip| clip.channel.sample_count = 3),
        "channel 0 has a bad target, arity or key range",
    );
    assert_fails(
        read(|clip| clip.times = vec![1.0, 0.0]),
        "channel 0 has keys out of time order",
    );
    assert_fails(
        read(|clip| clip.times[1] = f32::INFINITY),
        "a key time or value is not finite",
    );
    assert_fails(
        read(|clip| clip.cuts = vec![0.5, 0.25]),
        "the cut times are not finite and in order",
    );
    assert_fails(
        read(|clip| clip.header.duration_sec = -1.0),
        "the duration is not a finite, non-negative time",
    );
}
