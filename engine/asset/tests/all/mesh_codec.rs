use plana_asset::format::{AssetKind, Chunk, Container, MorphDelta, chunk};
use plana_asset::mesh_codec::{PackedList, read_triangles, read_vertices};

use crate::{assert_fails, container};

const SIDE: u32 = 40;

fn deltas() -> Vec<MorphDelta> {
    let delta = |index: u32| MorphDelta {
        position: [index as f32 * 0.37, -0.0, 1.0 / (index + 1) as f32],
        ..MorphDelta::default()
    };
    (0..SIDE * SIDE).map(delta).collect()
}

fn grid_triangles() -> Vec<u32> {
    let squares =
        (0..SIDE - 1).flat_map(|row| (0..SIDE - 1).map(move |column| row * SIDE + column));
    let corners = |first| {
        [
            first,
            first + 1,
            first + SIDE,
            first + SIDE,
            first + 1,
            first + SIDE + 1,
        ]
    };
    squares.flat_map(corners).collect()
}

#[test]
fn vertices_come_back_to_the_bit() {
    let deltas = deltas();
    let packed = PackedList::of_vertices(&deltas).unwrap();
    let file = container(AssetKind::Mesh, &[packed.chunk(chunk::VERTEX_MORPH)]);
    assert!(file.len() < size_of_val(&deltas[..]) / 2);
    let file = Container::open(&file, &[AssetKind::Mesh]).unwrap();
    let read: Vec<MorphDelta> =
        read_vertices(&file, chunk::VERTEX_MORPH, deltas.len() as u64).unwrap();
    let bytes = |deltas: &[MorphDelta]| bytemuck::cast_slice::<_, u8>(deltas).to_vec();
    assert_eq!(bytes(&read), bytes(&deltas));
}

#[test]
fn triangles_come_back_in_order_and_the_same_way_round() {
    let indices = grid_triangles();
    let packed = PackedList::of_triangles(&indices).unwrap();
    let file = container(AssetKind::Mesh, &[packed.chunk(chunk::INDICES)]);
    let file = Container::open(&file, &[AssetKind::Mesh]).unwrap();
    let read = read_triangles(&file, chunk::INDICES, indices.len() as u64).unwrap();
    assert_eq!(read.len(), indices.len());
    for (read, cooked) in read.chunks(3).zip(indices.chunks(3)) {
        let mut turned = read.to_vec();
        let is_same = (0..3).any(|_| {
            turned.rotate_left(1);
            turned == cooked
        });
        assert!(is_same, "{read:?} was {cooked:?}");
    }
}

#[test]
fn a_damaged_list_is_refused() {
    let indices = grid_triangles();
    let packed = PackedList::of_triangles(&indices).unwrap();
    let whole = packed.chunk(chunk::INDICES);
    let read = |chunk: Chunk, count: u32| {
        let file = container(AssetKind::Mesh, &[chunk]);
        let file = Container::open(&file, &[AssetKind::Mesh]).unwrap();
        read_triangles(&file, chunk::INDICES, count.into())
    };
    let count = whole.param0;
    assert_fails(read(whole, count + 3), &format!("holds {count} entries"));
    let cut_off = Chunk {
        payload: &whole.payload[..whole.payload.len() / 2],
        ..whole
    };
    assert_fails(read(cut_off, count), "chunk 'IDX0' is damaged");
    // More than any machine has memory for.
    let endless = Chunk {
        param0: u32::MAX,
        ..whole
    };
    assert_fails(read(endless, u32::MAX), "chunk 'IDX0' is damaged");
    let half_a_triangle = Chunk { param0: 4, ..whole };
    assert_fails(read(half_a_triangle, 4), "ends within a triangle");
}
