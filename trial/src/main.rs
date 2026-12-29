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

fn open_and_drop(mode: &str, path: &str) -> Result<()> {
    let file = StorageFile::GetFileFromPathAsync(&HSTRING::from(path))?.join()?;
    let clip = MediaClip::CreateFromFileAsync(&file)?.join()?;
    if mode != "clip_only" {
        let composition = MediaComposition::new()?;
        composition.Clips()?.Append(&clip)?;
        let still = composition.GetThumbnailAsync(TimeSpan { Duration: 1_000_000 }, 320, 160, VideoFramePrecision::NearestFrame)?.join()?;
        drop(still);
    }
    Ok(())
}
/// How long until nobody has the file open.
fn wait_for_release(path: &str) {
    use std::os::windows::fs::OpenOptionsExt;
    let start = std::time::Instant::now();
    while std::fs::OpenOptions::new().read(true).share_mode(0).open(path).is_err() {
        if start.elapsed().as_secs() > 10 { println!("never released"); break; }
        std::thread::yield_now();
    }
}
fn main() {
    let args: Vec<String> = std::env::args().collect();
    let (mode, seconds) = (args[1].as_str(), args[3].parse::<u64>().unwrap());
    let own = std::env::temp_dir().join(format!("trial_{}.mp4", std::process::id()));
    std::fs::copy(&args[2], &own).unwrap();
    let start = std::time::Instant::now();
    let mut count = 0;
    while start.elapsed().as_secs() < seconds {
        count += 1;
        let path = if mode == "other_name" {
            let link = std::env::temp_dir().join(format!("trial_{}_{count}.mp4", std::process::id()));
            std::fs::hard_link(&own, &link).unwrap();
            link
        } else { own.clone() };
        let path = path.to_string_lossy().into_owned();
        eprintln!("{count}");
        std::thread::scope(|scope| scope.spawn(|| open_and_drop(mode, &path).unwrap()).join().unwrap());
        if mode == "released" { wait_for_release(&path); }
        if mode == "pause" { std::thread::sleep(std::time::Duration::from_millis(100)); }
    }
    println!("ran {count}");
}
