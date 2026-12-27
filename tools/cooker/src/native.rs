//! The only module with `unsafe` code: safe functions around the C and C++ libraries that both cookers share.

use std::ffi::{CStr, c_char, c_int, c_void};

use crate::format::StaticVertex;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};

mod ffi {
    use super::{c_char, c_int, c_void};

    #[repr(C)]
    pub struct MeshStream {
        pub data: *const c_void,
        pub size: usize,
        pub stride: usize,
    }

    unsafe extern "C" {
        pub fn stbi_is_hdr_from_memory(bytes: *const u8, len: c_int) -> c_int;
        pub fn stbi_loadf_from_memory(
            bytes: *const u8,
            len: c_int,
            x: *mut c_int,
            y: *mut c_int,
            channels: *mut c_int,
            wanted: c_int,
        ) -> *mut f32;
        pub fn stbi_load_from_memory(
            bytes: *const u8,
            len: c_int,
            x: *mut c_int,
            y: *mut c_int,
            channels: *mut c_int,
            wanted: c_int,
        ) -> *mut u8;
        pub fn stbi_failure_reason() -> *const c_char;
        pub fn stb_vorbis_decode_memory(
            bytes: *const u8,
            len: c_int,
            channels: *mut c_int,
            sample_rate: *mut c_int,
            output: *mut *mut i16,
        ) -> c_int;
        pub fn free(pointer: *mut c_void);

        pub fn plana_convert_pcm16(
            samples: *const i16,
            frames: u64,
            channels: u32,
            sample_rate: u32,
            out_channels: u32,
            out_sample_rate: u32,
            out: *mut *mut f32,
        ) -> i64;
        pub fn plana_open_decoder(
            bytes: *const u8,
            size: usize,
            channels: u32,
            sample_rate: u32,
        ) -> *mut c_void;
        pub fn plana_decoder_channels(decoder: *const c_void) -> u32;
        pub fn plana_read_decoder(
            decoder: *mut c_void,
            out: *mut f32,
            frames: u64,
            ended: *mut i32,
        ) -> u64;
        pub fn plana_close_decoder(decoder: *mut c_void);

        pub fn plana_encode_bc5(
            rgba8: *const u8,
            width: usize,
            rows: usize,
            out: *mut u8,
            out_size: usize,
        ) -> i32;
        pub fn plana_encode_bc7(texels: *const u8, block_count: usize, out: *mut u8);

        pub fn opus_encoder_create(
            rate: i32,
            channels: c_int,
            application: c_int,
            error: *mut c_int,
        ) -> *mut c_void;
        pub fn opus_encoder_ctl(encoder: *mut c_void, request: c_int, ...) -> c_int;
        pub fn opus_encode_float(
            encoder: *mut c_void,
            pcm: *const f32,
            frames: c_int,
            data: *mut u8,
            max_bytes: i32,
        ) -> i32;
        pub fn opus_encoder_destroy(encoder: *mut c_void);
        pub fn opus_strerror(error: c_int) -> *const c_char;

        pub fn meshopt_generateVertexRemapMulti(
            destination: *mut u32,
            indices: *const u32,
            index_count: usize,
            vertex_count: usize,
            streams: *const MeshStream,
            stream_count: usize,
        ) -> usize;
        pub fn meshopt_generateVertexRemap(
            destination: *mut u32,
            indices: *const u32,
            index_count: usize,
            vertices: *const c_void,
            vertex_count: usize,
            vertex_size: usize,
        ) -> usize;
        pub fn meshopt_optimizeVertexCache(
            destination: *mut u32,
            indices: *const u32,
            index_count: usize,
            vertex_count: usize,
        );
        pub fn meshopt_optimizeOverdraw(
            destination: *mut u32,
            indices: *const u32,
            index_count: usize,
            positions: *const f32,
            vertex_count: usize,
            stride: usize,
            threshold: f32,
        );
        pub fn meshopt_optimizeVertexFetchRemap(
            destination: *mut u32,
            indices: *const u32,
            index_count: usize,
            vertex_count: usize,
        ) -> usize;
        pub fn meshopt_simplifyWithAttributes(
            destination: *mut u32,
            indices: *const u32,
            index_count: usize,
            positions: *const f32,
            vertex_count: usize,
            positions_stride: usize,
            attributes: *const f32,
            attributes_stride: usize,
            weights: *const f32,
            attribute_count: usize,
            vertex_lock: *const u8,
            target_index_count: usize,
            target_error: f32,
            options: u32,
            result_error: *mut f32,
        ) -> usize;
    }
}

/// Memory that a C library allocated and `free` releases.
struct Allocated<T>(*mut T);

impl<T: Copy> Allocated<T> {
    /// # Safety
    /// The memory must hold `count` values.
    unsafe fn to_vec(&self, count: usize) -> Vec<T> {
        // SAFETY: the caller promises it.
        unsafe { std::slice::from_raw_parts(self.0, count) }.to_vec()
    }
}
impl<T> Drop for Allocated<T> {
    fn drop(&mut self) {
        // SAFETY: the pointer is null or comes from malloc, and nothing else frees it.
        unsafe { ffi::free(self.0.cast()) };
    }
}

#[derive(Clone)]
pub enum DecodedPixels {
    Rgba8(Vec<u8>),
    Rgba32F(Vec<f32>),
}

/// Decodes PNG, JPEG, TGA or HDR bytes to four components a pixel.
pub fn decode_image(bytes: &[u8]) -> Result<(u32, u32, DecodedPixels)> {
    let length = c_int::try_from(bytes.len())
        .ok()
        .filter(|&length| length > 0);
    let Some(length) = length else {
        bail!("Encoded image byte buffer is empty or exceeds maximum supported size");
    };
    let (mut width, mut height, mut channels) = (0, 0, 0);
    let failure = || {
        // SAFETY: stb returns null or a string literal.
        let reason = unsafe { ffi::stbi_failure_reason() };
        // SAFETY: as above.
        let text = if reason.is_null() {
            c"unknown image"
        } else {
            unsafe { CStr::from_ptr(reason) }
        };
        Error::invalid(text.to_string_lossy())
    };
    let size = |width: c_int, height: c_int| -> Result<(u32, u32, usize)> {
        match (u32::try_from(width), u32::try_from(height)) {
            (Ok(w @ 1..), Ok(h @ 1..)) => Ok((w, h, w as usize * h as usize * 4)),
            _ => Err(failure()),
        }
    };
    // SAFETY: the pointer and the length describe `bytes`; the outputs are valid; stb allocates width * height * 4.
    unsafe {
        if ffi::stbi_is_hdr_from_memory(bytes.as_ptr(), length) != 0 {
            let pixels = Allocated(ffi::stbi_loadf_from_memory(
                bytes.as_ptr(),
                length,
                &raw mut width,
                &raw mut height,
                &raw mut channels,
                4,
            ));
            if pixels.0.is_null() {
                return Err(failure());
            }
            let (width, height, count) = size(width, height)?;
            return Ok((width, height, DecodedPixels::Rgba32F(pixels.to_vec(count))));
        }
        let pixels = Allocated(ffi::stbi_load_from_memory(
            bytes.as_ptr(),
            length,
            &raw mut width,
            &raw mut height,
            &raw mut channels,
            4,
        ));
        if pixels.0.is_null() {
            return Err(failure());
        }
        let (width, height, count) = size(width, height)?;
        Ok((width, height, DecodedPixels::Rgba8(pixels.to_vec(count))))
    }
}

pub struct Pcm16 {
    pub channels: u32,
    pub sample_rate: u32,
    pub samples: Vec<i16>,
}

pub fn decode_ogg_vorbis(bytes: &[u8]) -> Option<Pcm16> {
    let length = c_int::try_from(bytes.len()).ok()?;
    let (mut channels, mut sample_rate, mut samples) = (0, 0, std::ptr::null_mut());
    // SAFETY: the pointer and the length describe `bytes`; the outputs are valid.
    let frames = unsafe {
        ffi::stb_vorbis_decode_memory(
            bytes.as_ptr(),
            length,
            &raw mut channels,
            &raw mut sample_rate,
            &raw mut samples,
        )
    };
    let samples = Allocated(samples);
    let frames = usize::try_from(frames)
        .ok()
        .filter(|&frames| frames > 0 && !samples.0.is_null())?;
    let channels = u32::try_from(channels)
        .ok()
        .filter(|&channels| channels > 0)?;
    let sample_rate = u32::try_from(sample_rate).ok().filter(|&rate| rate > 0)?;
    // SAFETY: stb_vorbis allocates at least frames * channels samples.
    Some(Pcm16 {
        channels,
        sample_rate,
        samples: unsafe { samples.to_vec(frames * channels as usize) },
    })
}

pub fn convert_pcm16(pcm: &Pcm16, channels: u32, sample_rate: u32) -> Option<Vec<f32>> {
    let frames = pcm.samples.len() / pcm.channels as usize;
    let mut out = std::ptr::null_mut();
    // SAFETY: `samples` holds `frames` frames of `pcm.channels` samples; the output is valid.
    let written = unsafe {
        ffi::plana_convert_pcm16(
            pcm.samples.as_ptr(),
            frames as u64,
            pcm.channels,
            pcm.sample_rate,
            channels,
            sample_rate,
            &raw mut out,
        )
    };
    let out = Allocated(out);
    let written = usize::try_from(written).ok()?;
    // SAFETY: the converter wrote that many frames of `channels` samples.
    Some(unsafe { out.to_vec(written * channels as usize) })
}

/// A decoder of WAV, FLAC or MP3 bytes.
pub struct AudioDecoder<'a> {
    decoder: *mut c_void,
    bytes: std::marker::PhantomData<&'a [u8]>,
}

impl<'a> AudioDecoder<'a> {
    /// Keeps the file's own channels and rate for 0.
    pub fn open(bytes: &'a [u8], channels: u32, sample_rate: u32) -> Option<Self> {
        // SAFETY: the decoder borrows `bytes` for as long as it lives.
        let decoder =
            unsafe { ffi::plana_open_decoder(bytes.as_ptr(), bytes.len(), channels, sample_rate) };
        (!decoder.is_null()).then_some(Self {
            decoder,
            bytes: std::marker::PhantomData,
        })
    }

    pub fn channels(&self) -> u32 {
        // SAFETY: the decoder is open.
        unsafe { ffi::plana_decoder_channels(self.decoder) }
    }

    pub fn read_all(&mut self) -> Vec<f32> {
        const BLOCK_FRAMES: usize = 4096;
        let channels = self.channels() as usize;
        let mut block = vec![0.0; BLOCK_FRAMES * channels];
        let mut samples = Vec::new();
        loop {
            let mut ended = 0;
            // SAFETY: the block holds BLOCK_FRAMES frames.
            let read = unsafe {
                ffi::plana_read_decoder(
                    self.decoder,
                    block.as_mut_ptr(),
                    BLOCK_FRAMES as u64,
                    &raw mut ended,
                )
            };
            let read = usize::try_from(read).unwrap_or(0);
            samples.extend_from_slice(&block[..read * channels]);
            if ended != 0 || read == 0 {
                return samples;
            }
        }
    }
}
impl Drop for AudioDecoder<'_> {
    fn drop(&mut self) {
        // SAFETY: the decoder is open and closes once.
        unsafe { ffi::plana_close_decoder(self.decoder) };
    }
}

pub struct OpusEncoder {
    encoder: *mut c_void,
    channels: u32,
}

fn opus_error(what: &str, error: c_int) -> Error {
    // SAFETY: opus_strerror returns a string literal for every number.
    let text = unsafe { CStr::from_ptr(ffi::opus_strerror(error)) };
    Error::new(
        ErrorCode::Internal,
        format!("{what} failed: {}", text.to_string_lossy()),
    )
}

impl OpusEncoder {
    const APPLICATION_AUDIO: c_int = 2049;
    const SET_BITRATE: c_int = 4002;
    const SET_COMPLEXITY: c_int = 4010;
    const SET_SIGNAL: c_int = 4024;
    const SIGNAL_MUSIC: c_int = 3002;
    const GET_LOOKAHEAD: c_int = 4027;

    /// A music encoder of the highest complexity.
    pub fn new(sample_rate: u32, channels: u32, bitrate: u32) -> Result<Self> {
        let (Ok(rate), Ok(channel_count), Ok(bitrate)) = (
            i32::try_from(sample_rate),
            c_int::try_from(channels),
            i32::try_from(bitrate),
        ) else {
            bail!("audio settings are out of range");
        };
        let mut error = 0;
        // SAFETY: the output is valid; the settings take one i32 each.
        unsafe {
            let encoder = ffi::opus_encoder_create(
                rate,
                channel_count,
                Self::APPLICATION_AUDIO,
                &raw mut error,
            );
            if encoder.is_null() || error != 0 {
                return Err(opus_error("opus_encoder_create", error));
            }
            let made = Self { encoder, channels };
            ffi::opus_encoder_ctl(encoder, Self::SET_BITRATE, bitrate);
            ffi::opus_encoder_ctl(encoder, Self::SET_SIGNAL, Self::SIGNAL_MUSIC);
            ffi::opus_encoder_ctl(encoder, Self::SET_COMPLEXITY, 10_i32);
            Ok(made)
        }
    }

    pub fn lookahead(&self) -> u32 {
        let mut lookahead = 0_i32;
        // SAFETY: the request writes one i32.
        unsafe { ffi::opus_encoder_ctl(self.encoder, Self::GET_LOOKAHEAD, &raw mut lookahead) };
        u32::try_from(lookahead).unwrap_or(0)
    }

    /// Encodes one packet of interleaved samples into `out` and returns its size.
    pub fn encode(&mut self, samples: &[f32], out: &mut [u8]) -> Result<usize> {
        let frames = c_int::try_from(samples.len() / self.channels as usize).unwrap_or(0);
        let capacity = i32::try_from(out.len()).unwrap_or(i32::MAX);
        // SAFETY: the pointers and sizes describe the slices.
        let size = unsafe {
            ffi::opus_encode_float(
                self.encoder,
                samples.as_ptr(),
                frames,
                out.as_mut_ptr(),
                capacity,
            )
        };
        usize::try_from(size).map_err(|_| opus_error("opus_encode_float", size))
    }
}
impl Drop for OpusEncoder {
    fn drop(&mut self) {
        // SAFETY: the encoder is destroyed once.
        unsafe { ffi::opus_encoder_destroy(self.encoder) };
    }
}

/// Encodes blocks of 4x4 RGBA8 texels to BC7.
pub fn encode_bc7(blocks: &[[u8; 64]], out: &mut [u8]) {
    assert_eq!(out.len(), blocks.len() * 16);
    // SAFETY: a block has 64 bytes of texels and 16 bytes of output.
    unsafe { ffi::plana_encode_bc7(blocks.as_ptr().cast(), blocks.len(), out.as_mut_ptr()) };
}

/// Encodes one row of blocks (up to four rows of RGBA8 texels) to BC5.
pub fn encode_bc5(rgba8: &[u8], width: usize, out: &mut [u8]) -> Result<()> {
    let rows = rgba8.len() / (width * 4);
    // SAFETY: `rgba8` holds `rows` rows; the function checks the size of the output.
    let status =
        unsafe { ffi::plana_encode_bc5(rgba8.as_ptr(), width, rows, out.as_mut_ptr(), out.len()) };
    if status < 0 {
        bail!("block encoding failed (HRESULT {status:#010x})");
    }
    Ok(())
}

fn check_indices(indices: &[u32], vertex_count: usize) {
    assert!(indices.len().is_multiple_of(3), "a triangle list");
    assert!(
        indices.iter().all(|&index| (index as usize) < vertex_count),
        "every index names a vertex"
    );
}

/// Which new vertex each vertex becomes when equal ones are merged; and how many remain.
/// Each stream gives the bytes of all vertices.
pub fn unique_vertex_remap(vertex_count: usize, streams: &[&[u8]]) -> (Vec<u32>, usize) {
    let mut remap = vec![0; vertex_count];
    let streams: Vec<_> = streams
        .iter()
        .map(|bytes| {
            let size = bytes.len() / vertex_count;
            assert!(
                bytes.len() == size * vertex_count && (1..=256).contains(&size),
                "whole vertices"
            );
            ffi::MeshStream {
                data: bytes.as_ptr().cast(),
                size,
                stride: size,
            }
        })
        .collect();
    // SAFETY: every stream holds `vertex_count` vertices of its size.
    let unique = unsafe {
        if let [only] = streams.as_slice() {
            ffi::meshopt_generateVertexRemap(
                remap.as_mut_ptr(),
                std::ptr::null(),
                vertex_count,
                only.data,
                vertex_count,
                only.size,
            )
        } else {
            ffi::meshopt_generateVertexRemapMulti(
                remap.as_mut_ptr(),
                std::ptr::null(),
                vertex_count,
                vertex_count,
                streams.as_ptr(),
                streams.len(),
            )
        }
    };
    (remap, unique)
}

pub fn optimize_vertex_cache(indices: &mut [u32], vertex_count: usize) {
    check_indices(indices, vertex_count);
    let pointer = indices.as_mut_ptr();
    // SAFETY: works in place; every index names a vertex.
    unsafe { ffi::meshopt_optimizeVertexCache(pointer, pointer, indices.len(), vertex_count) };
}

pub fn optimize_overdraw(indices: &mut [u32], vertices: &[StaticVertex], threshold: f32) {
    check_indices(indices, vertices.len());
    let pointer = indices.as_mut_ptr();
    // SAFETY: works in place; a vertex begins with its position.
    unsafe {
        ffi::meshopt_optimizeOverdraw(
            pointer,
            pointer,
            indices.len(),
            vertices.as_ptr().cast(),
            vertices.len(),
            size_of::<StaticVertex>(),
            threshold,
        );
    }
}

/// Which place each vertex gets when they are ordered by their first use.
pub fn vertex_fetch_remap(indices: &[u32], vertex_count: usize) -> Vec<u32> {
    check_indices(indices, vertex_count);
    let mut remap = vec![0; vertex_count];
    // SAFETY: every index names a vertex.
    unsafe {
        ffi::meshopt_optimizeVertexFetchRemap(
            remap.as_mut_ptr(),
            indices.as_ptr(),
            indices.len(),
            vertex_count,
        );
    }
    remap
}

pub struct Simplified {
    pub indices: Vec<u32>,
    pub error: f32,
}

/// Simplifies a mesh by its positions and by the nine floats from its normal to its texture coordinates.
pub fn simplify(
    indices: &[u32],
    vertices: &[StaticVertex],
    weights: &[f32; 9],
    locked: &[u8],
    target_count: usize,
    max_error: f32,
) -> Simplified {
    check_indices(indices, vertices.len());
    assert_eq!(locked.len(), vertices.len());
    let mut simplified = vec![0; indices.len()];
    let mut error = 0.0;
    // SAFETY: every index names a vertex; the nine floats after the position are inside each vertex.
    let count = unsafe {
        ffi::meshopt_simplifyWithAttributes(
            simplified.as_mut_ptr(),
            indices.as_ptr(),
            indices.len(),
            vertices.as_ptr().cast(),
            vertices.len(),
            size_of::<StaticVertex>(),
            vertices.as_ptr().cast::<f32>().add(3),
            size_of::<StaticVertex>(),
            weights.as_ptr(),
            weights.len(),
            locked.as_ptr(),
            target_count,
            max_error,
            0,
            &raw mut error,
        )
    };
    simplified.truncate(count);
    Simplified {
        indices: simplified,
        error,
    }
}
