use std::io::Cursor;
use std::path::Path;

use image::{ImageFormat, RgbaImage};
use plana_core::error::{Error, ErrorCode, Result};
use windows::Foundation::TimeSpan;
use windows::Graphics::Imaging::{
    BitmapAlphaMode, BitmapDecoder, BitmapPixelFormat, BitmapTransform, ColorManagementMode,
    ExifOrientationMode,
};
use windows::Media::Editing::{MediaClip, MediaComposition, VideoFramePrecision};
use windows::Storage::StorageFile;
use windows::core::HSTRING;

/// Windows counts time in 100 ns.
const TICKS_PER_SEC: f64 = 1e7;

pub struct Video {
    composition: MediaComposition,
    size: (u32, u32),
    pub duration_sec: f64,
}

impl Video {
    pub fn open(file: &Path) -> Result<Self> {
        Self::open_file(file).map_err(|error| told_by_windows(&error))
    }

    fn open_file(file: &Path) -> windows::core::Result<Self> {
        // It takes neither a relative path nor another separator, which this changes too.
        let path = HSTRING::from(std::path::absolute(file)?.as_path());
        let file = StorageFile::GetFileFromPathAsync(&path)?.join()?;
        let clip = MediaClip::CreateFromFileAsync(&file)?.join()?;
        let picture = clip.GetVideoEncodingProperties()?;
        let composition = MediaComposition::new()?;
        composition.Clips()?.Append(&clip)?;
        Ok(Self {
            composition,
            size: (picture.Width()?, picture.Height()?),
            duration_sec: clip.OriginalDuration()?.Duration as f64 / TICKS_PER_SEC,
        })
    }

    /// A PNG file, made smaller where it is larger than `largest`; `None` after the last picture.
    pub fn read_still(&self, at_sec: f64, largest: (u32, u32)) -> Result<Option<Vec<u8>>> {
        if at_sec >= self.duration_sec {
            return Ok(None);
        }
        let still = self.decode_still(at_sec, largest);
        let still = still.map_err(|error| told_by_windows(&error))?;
        let mut png = Cursor::new(Vec::new());
        still
            .write_to(&mut png, ImageFormat::Png)
            .map_err(|error| Error::new(ErrorCode::Internal, format!("PNG encoding: {error}")))?;
        Ok(Some(png.into_inner()))
    }

    fn decode_still(&self, at_sec: f64, largest: (u32, u32)) -> windows::core::Result<RgbaImage> {
        let scale = [(largest.0, self.size.0), (largest.1, self.size.1)]
            .map(|(largest, size)| f64::from(largest) / f64::from(size))
            .into_iter()
            .fold(1.0, f64::min);
        let scaled = |size: u32| (f64::from(size) * scale).max(1.0) as i32;
        let at = TimeSpan {
            Duration: (at_sec * TICKS_PER_SEC) as i64,
        };
        let still = self
            .composition
            .GetThumbnailAsync(
                at,
                scaled(self.size.0),
                scaled(self.size.1),
                VideoFramePrecision::NearestFrame,
            )?
            .join()?;
        let decoder = BitmapDecoder::CreateAsync(&still)?.join()?;
        let pixels = decoder
            .GetPixelDataTransformedAsync(
                BitmapPixelFormat::Rgba8,
                BitmapAlphaMode::Ignore,
                &BitmapTransform::new()?,
                ExifOrientationMode::IgnoreExifOrientation,
                ColorManagementMode::DoNotColorManage,
            )?
            .join()?;
        let (width, height) = (decoder.PixelWidth()?, decoder.PixelHeight()?);
        let rgba8 = pixels.DetachPixelData()?.to_vec();
        let still = RgbaImage::from_raw(width, height, rgba8);
        Ok(still.expect("Windows gives all pixels of the size that it tells"))
    }
}

fn told_by_windows(error: &windows::core::Error) -> Error {
    let message = format!("Windows cannot read the video: {error}");
    Error::new(ErrorCode::Unsupported, message)
}
