//! The lists of a mesh as a cooked file holds them, packed without a loss by meshoptimizer.

use std::fmt::Display;

use bytemuck::Pod;
use plana_core::bail;
use plana_core::error::{Error, Result};

use crate::format::{Chunk, Container, chunk_name, count_u32};

/// No list is packed tighter: of up to 256 vertices, every four bytes of each leave at least one.
const MOST_BYTES_PER_PACKED_BYTE: u64 = 1024;

pub struct PackedList {
    count: u32,
    bytes: Vec<u8>,
}

impl PackedList {
    pub fn of_vertices<T: Pod>(vertices: &[T]) -> Result<Self> {
        let (count, vertex_bytes) = (vertices.len(), size_of::<T>());
        let vertices = bytemuck::cast_slice(vertices);
        let most_bytes = meshoptimizer::encode_vertex_buffer_bound(count, vertex_bytes);
        let bytes = packed(most_bytes, |bytes, most_bytes| {
            meshoptimizer::encode_vertex_buffer(bytes, most_bytes, vertices, count, vertex_bytes)
        })?;
        Ok(Self {
            count: count_u32(count)?,
            bytes,
        })
    }

    /// Three indices per triangle. Reading them back may start a triangle at another of its corners.
    pub fn of_triangles(indices: &[u32]) -> Result<Self> {
        let vertex_count = indices.iter().max().map_or(0, |&last| last as usize + 1);
        let most_bytes = meshoptimizer::encode_index_buffer_bound(indices.len(), vertex_count);
        let bytes = packed(most_bytes, |bytes, most_bytes| {
            meshoptimizer::encode_index_buffer(bytes, most_bytes, indices, indices.len())
        })?;
        Ok(Self {
            count: count_u32(indices.len())?,
            bytes,
        })
    }

    pub fn chunk(&self, id: u32) -> Chunk<'_> {
        Chunk {
            param0: self.count,
            ..Chunk::new(id, &self.bytes)
        }
    }
}

fn packed(
    most_bytes: meshoptimizer::Result<usize>,
    pack: impl FnOnce(&mut [u8], usize) -> meshoptimizer::Result<usize>,
) -> Result<Vec<u8>> {
    let pack = || {
        let most_bytes = most_bytes?;
        let mut bytes = vec![0; most_bytes];
        let used = pack(&mut bytes, most_bytes)?;
        bytes.truncate(used);
        Ok(bytes)
    };
    pack().map_err(|error: meshoptimizer::Error| {
        Error::invalid(format!("meshoptimizer cannot pack it: {error}"))
    })
}

pub fn read_vertices<T: Pod>(container: &Container, id: u32, count: u64) -> Result<Vec<T>> {
    let (bytes, count) = packed_bytes::<T>(container, id, count)?;
    let mut vertices = vec![T::zeroed(); count];
    let target = bytemuck::cast_slice_mut(&mut vertices);
    meshoptimizer::decode_vertex_buffer(target, count, size_of::<T>(), bytes, bytes.len())
        .map_err(|error| damaged(id, error))?;
    Ok(vertices)
}

pub fn read_triangles(container: &Container, id: u32, count: u64) -> Result<Vec<u32>> {
    let (bytes, count) = packed_bytes::<u32>(container, id, count)?;
    if !count.is_multiple_of(3) {
        bail!("chunk '{}' ends within a triangle", chunk_name(id));
    }
    let mut indices = vec![0; count];
    meshoptimizer::decode_index_buffer(&mut indices, count, bytes, bytes.len())
        .map_err(|error| damaged(id, error))?;
    Ok(indices)
}

fn packed_bytes<'a, T>(
    container: &Container<'a>,
    id: u32,
    count: u64,
) -> Result<(&'a [u8], usize)> {
    let (entry, bytes) = container.required(id)?;
    if u64::from(entry.param0) != count {
        bail!(
            "chunk '{}' holds {} entries, not {count}",
            chunk_name(id),
            entry.param0
        );
    }
    let is_plausible =
        count * size_of::<T>() as u64 <= bytes.len() as u64 * MOST_BYTES_PER_PACKED_BYTE;
    if !is_plausible {
        return Err(damaged(id, "too short for its entries"));
    }
    Ok((bytes, entry.param0 as usize))
}

fn damaged(id: u32, reason: impl Display) -> Error {
    Error::invalid(format!("chunk '{}' is damaged: {reason}", chunk_name(id)))
}
