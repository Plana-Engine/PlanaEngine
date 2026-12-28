//! rav1d has only the C interface of dav1d, so everything unsafe about it is here.
#![allow(unsafe_code)]

use std::ffi::c_int;
use std::ptr::NonNull;

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use rav1d::Dav1dResult;
use rav1d::include::dav1d::data::Dav1dData;
use rav1d::include::dav1d::dav1d::{Dav1dContext, Dav1dSettings};
use rav1d::include::dav1d::headers::DAV1D_PIXEL_LAYOUT_I420;
use rav1d::include::dav1d::picture::Dav1dPicture;
use rav1d::src::lib as dav1d;

const OK: Dav1dResult = Dav1dResult(0);
const NOT_NOW: Dav1dResult = Dav1dResult(-libc::EAGAIN);

pub struct Av1Decoder {
    context: Option<Dav1dContext>,
}

/// Bytes on their way into the decoder.
struct Data(Dav1dData);

impl Data {
    fn copy_of(bytes: &[u8]) -> Result<Self> {
        let mut data = Dav1dData::default();
        // SAFETY: `data` may be written to.
        let place =
            unsafe { dav1d::dav1d_data_create(Some(NonNull::from(&mut data)), bytes.len()) };
        let Some(place) = NonNull::new(place) else {
            bail!("no memory for {} bytes", bytes.len());
        };
        // SAFETY: `place` has room for as many bytes as were asked for, and nobody else knows it yet.
        unsafe { place.copy_from_nonoverlapping(NonNull::from(bytes).cast(), bytes.len()) };
        Ok(Self(data))
    }
}

impl Drop for Data {
    fn drop(&mut self) {
        // SAFETY: the data is empty or from `dav1d_data_create`.
        unsafe { dav1d::dav1d_data_unref(Some(NonNull::from(&mut self.0))) };
    }
}

/// A decoded picture, which stays the decoder's.
pub struct Av1Picture(Dav1dPicture);

impl Drop for Av1Picture {
    fn drop(&mut self) {
        // SAFETY: the picture is empty or from `dav1d_get_picture`.
        unsafe { dav1d::dav1d_picture_unref(Some(NonNull::from(&mut self.0))) };
        // rav1d 1.1 leaves an empty picture behind that owns a new allocation, and never frees it.
        if let Some(left) = self.0.itut_t35_ref.take() {
            // SAFETY: the call above made it from an `Arc`, and nobody else took it.
            drop(unsafe { left.into_arc() });
        }
    }
}

impl Av1Picture {
    pub fn size(&self) -> (u32, u32) {
        (self.0.p.w as u32, self.0.p.h as u32)
    }

    pub fn bits(&self) -> i32 {
        self.0.p.bpc
    }

    /// Whether it has 8 bits, and its colors half the width and height of its brightness.
    pub fn is_8_bit_420(&self) -> bool {
        self.0.p.bpc == 8 && self.0.p.layout == DAV1D_PIXEL_LAYOUT_I420
    }

    /// The pixels of a plane, row by row without gaps: brightness, blue, red. Only for `is_8_bit_420`.
    pub fn copy_plane(&self, plane: usize, pixels: &mut Vec<u8>) {
        pixels.clear();
        assert!(self.is_8_bit_420());
        let half = usize::from(plane > 0);
        let [width, height] =
            [self.0.p.w, self.0.p.h].map(|side| (side as usize).div_ceil(1 + half));
        let Some(first) = self.0.data[plane] else {
            return;
        };
        for row in 0..height {
            // SAFETY: the decoder's plane has `height` rows of at least `width` bytes, `stride` apart, and does not
            // change while the picture lives.
            let row = unsafe {
                let begin = first
                    .cast::<u8>()
                    .offset(row as isize * self.0.stride[half]);
                NonNull::slice_from_raw_parts(begin, width).as_ref()
            };
            pixels.extend_from_slice(row);
        }
    }
}

impl Av1Decoder {
    pub fn new(max_pixels: u32) -> Result<Self> {
        let mut settings = std::mem::MaybeUninit::<Dav1dSettings>::uninit();
        // SAFETY: the call writes all settings.
        let mut settings = unsafe {
            dav1d::dav1d_default_settings(NonNull::from(&mut settings).cast());
            settings.assume_init()
        };
        // Each picture comes out as soon as its data went in.
        settings.max_frame_delay = 1;
        settings.frame_size_limit = max_pixels;
        let mut context = None;
        // SAFETY: both may be read and written.
        let opened = unsafe {
            dav1d::dav1d_open(
                Some(NonNull::from(&mut context)),
                Some(NonNull::from(&mut settings)),
            )
        };
        if opened != OK || context.is_none() {
            return Err(Error::new(
                ErrorCode::Unsupported,
                "the AV1 decoder did not start",
            ));
        }
        Ok(Self { context })
    }

    /// Decodes a frame. `None` when it shows nothing.
    pub fn decode(&mut self, bytes: &[u8]) -> Result<Option<Av1Picture>> {
        let mut data = Data::copy_of(bytes)?;
        let mut shown = None;
        while data.0.sz > 0 {
            // SAFETY: the context is open, and the data may be read and written.
            let sent =
                unsafe { dav1d::dav1d_send_data(self.context, Some(NonNull::from(&mut data.0))) };
            let picture = match sent {
                OK | NOT_NOW => self.take_picture()?,
                Dav1dResult(code) => return does_not_decode(code),
            };
            if sent == NOT_NOW && picture.is_none() {
                bail!("the decoder takes no more data");
            }
            shown = picture.or(shown);
        }
        Ok(self.take_picture()?.or(shown))
    }

    fn take_picture(&mut self) -> Result<Option<Av1Picture>> {
        let mut picture = Av1Picture(Dav1dPicture::default());
        // SAFETY: the context is open, and the picture may be written.
        match unsafe { dav1d::dav1d_get_picture(self.context, Some(NonNull::from(&mut picture.0))) }
        {
            OK => Ok(Some(picture)),
            NOT_NOW => Ok(None),
            Dav1dResult(code) => does_not_decode(code),
        }
    }

    /// The next data begins the video again.
    pub fn restart(&mut self) {
        if let Some(context) = self.context {
            // SAFETY: the context is open.
            unsafe { dav1d::dav1d_flush(context) };
        }
    }
}

fn does_not_decode<T>(code: c_int) -> Result<T> {
    bail!("it does not decode (error {code})")
}

impl Drop for Av1Decoder {
    fn drop(&mut self) {
        // SAFETY: the context is open, and nobody uses it after this. Pictures keep their own pixels alive.
        unsafe { dav1d::dav1d_close(Some(NonNull::from(&mut self.context))) };
    }
}
