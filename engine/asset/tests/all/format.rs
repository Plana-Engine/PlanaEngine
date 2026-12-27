use bytemuck::bytes_of;
use plana_asset::format::{
    AssetKind, Chunk, ChunkEntry, Container, ContainerHeader, MAX_CONTAINER_CHUNKS, PixelFormat,
    SCHEMA_VERSION, chunk, serialize_container,
};
use plana_core::bytes::read_pod;
use plana_core::uuid::Uuid;

use crate::{assert_fails, container};

#[test]
fn a_mip_is_sized_by_texels_or_by_whole_blocks() {
    assert_eq!(PixelFormat::Rgba8Srgb.mip_bytes(3, 2), 24);
    assert_eq!(PixelFormat::Rgba16Float.mip_bytes(3, 2), 48);
    assert_eq!(PixelFormat::Rgba32Float.mip_bytes(3, 2), 96);
    assert_eq!(PixelFormat::Bc7Srgb.mip_bytes(8, 8), 64);
    assert_eq!(PixelFormat::Bc5Unorm.mip_bytes(5, 1), 32);
    assert_eq!(PixelFormat::Bc7Unorm.mip_bytes(1, 1), 16);
}

#[test]
fn a_container_gives_back_its_chunks() {
    let first = [10, 20, 30, 40, 50];
    let chunks = [
        Chunk::new(chunk::MESH_HEADER, &first),
        Chunk::new(chunk::INDEX_U32, &[99, 88, 77]),
    ];
    let source = Uuid::from_name("unit-test-source");
    let cooked = serialize_container(AssetKind::Mesh, source, &chunks).unwrap();
    assert_ne!(cooked.hash, Uuid::default());
    let read = Container::open(&cooked.bytes, &[AssetKind::Mesh]).unwrap();
    assert_eq!(read.content_hash(), cooked.hash);
    assert_eq!(read.chunk(chunk::MESH_HEADER), Some(&first[..]));
    assert_eq!(read.chunk(chunk::INDEX_U32), Some(&[99, 88, 77][..]));
    assert_eq!(read.chunk(chunk::VERTEX_BASE), None);
}

#[test]
fn a_container_with_too_many_chunks_is_not_written() {
    let chunks: Vec<Chunk> = (0..=MAX_CONTAINER_CHUNKS)
        .map(|_| Chunk::new(chunk::MESH_HEADER, &[1, 2, 3, 4]))
        .collect();
    assert_fails(
        serialize_container(AssetKind::Mesh, Uuid::default(), &chunks),
        "4097 chunks; a container holds at most 4096",
    );
}

fn check_changed(expected: &str, change: impl FnOnce(&mut ContainerHeader, &mut ChunkEntry)) {
    const HEADER_BYTES: usize = size_of::<ContainerHeader>();
    let payload = [1, 2, 3, 4];
    let mut bytes = container(AssetKind::Mesh, &[Chunk::new(chunk::MESH_HEADER, &payload)]);
    let mut header: ContainerHeader = read_pod(&bytes, 0).unwrap();
    let mut entry: ChunkEntry = read_pod(&bytes, HEADER_BYTES).unwrap();
    change(&mut header, &mut entry);
    bytes[..HEADER_BYTES].copy_from_slice(bytes_of(&header));
    bytes[HEADER_BYTES..][..size_of::<ChunkEntry>()].copy_from_slice(bytes_of(&entry));
    assert_fails(Container::open(&bytes, &[AssetKind::Mesh]), expected);
}

#[test]
fn a_damaged_container_says_what_is_wrong() {
    let whole = container(
        AssetKind::Mesh,
        &[Chunk::new(chunk::MESH_HEADER, &[1, 2, 3, 4])],
    );
    assert_fails(
        Container::parse(&whole[..10]),
        "shorter than a container header",
    );
    assert_fails(Container::parse(&whole[..72]), "the chunk table is cut off");
    assert_fails(
        Container::open(&whole, &[AssetKind::Texture]),
        "a 'Mesh' container",
    );

    check_changed("not an asset container (wrong magic)", |header, _| {
        header.magic = 0;
    });
    check_changed("cook it again", |header, _| {
        header.schema_version = SCHEMA_VERSION + 1;
    });
    check_changed("kind 'Unknown' with 1 chunks", |header, _| header.kind = 0);
    check_changed("kind 'Mesh' with 5000 chunks", |header, _| {
        header.chunk_count = 5000;
    });
    let past_the_end = "chunk 'MSHD' lies past the end of the container";
    check_changed(past_the_end, |_, entry| entry.size_bytes = 1 << 20);
    check_changed("the header claims 17179869184 bytes", |header, entry| {
        header.total_file_bytes = 16 << 30;
        entry.size_bytes = 8 << 30;
    });
    check_changed(past_the_end, |_, entry| entry.offset_bytes = u64::MAX - 1);
}
