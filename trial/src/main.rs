use windows::Foundation::TimeSpan;
use windows::Graphics::Imaging::*;
use windows::Media::Editing::*;
use windows::Storage::StorageFile;
use windows::core::{HSTRING, Result};
fn step(text: &str) { eprintln!("{text}"); }
fn pixels(still: &ImageStream) -> Result<usize> {
    let decoder = BitmapDecoder::CreateAsync(still)?.join()?;
    let pixels = decoder.GetPixelDataTransformedAsync(BitmapPixelFormat::Rgba8, BitmapAlphaMode::Ignore, &BitmapTransform::new()?, ExifOrientationMode::IgnoreExifOrientation, ColorManagementMode::DoNotColorManage)?.join()?;
    Ok(pixels.DetachPixelData()?.len())
}
fn read(mode: &str, file: &str, count: i64) -> Result<()> {
    step("open");
    let file = StorageFile::GetFileFromPathAsync(&HSTRING::from(file))?.join()?;
    let clip = MediaClip::CreateFromFileAsync(&file)?.join()?;
    let composition = MediaComposition::new()?;
    composition.Clips()?.Append(&clip)?;
    let at = |n: i64| TimeSpan { Duration: 30_000_000 * (2 * n + 1) / (2 * count) };
    if mode == "batch" {
        step("batch");
        let times: windows_collections::IIterable<TimeSpan> = (0..count).map(at).collect::<Vec<_>>().into();
        let stills = composition.GetThumbnailsAsync(&times, 320, 160, VideoFramePrecision::NearestFrame)?.join()?;
        for n in 0..stills.Size()? { step("decode"); pixels(&stills.GetAt(n)?)?; }
    } else {
        for n in 0..count {
            step("thumbnail");
            let still = composition.GetThumbnailAsync(at(n), 320, 160, VideoFramePrecision::NearestFrame)?.join()?;
            step("decode");
            if mode != "no_decode" { pixels(&still)?; }
            if mode == "leak_stills" { std::mem::forget(still); }
        }
    }
    step("drop");
    if mode == "leak" { std::mem::forget((file, clip, composition)); }
    Ok(())
}
fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args[1] == "mta" { unsafe { _ = windows::Win32::System::Com::CoIncrementMTAUsage(); } }
    if args[1] == "one_thread" {
        for count in [6, 1] { read(&args[1], &args[2], count).unwrap(); }
    } else {
        for count in [6, 1] {
            std::thread::scope(|scope| scope.spawn(|| read(&args[1], &args[2], count).unwrap()).join().unwrap());
            step("thread over");
        }
    }
    step("end");
}
