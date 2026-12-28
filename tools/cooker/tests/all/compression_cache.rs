use std::fs::{self, File};
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use plana_asset::format::{PixelFormat, content_hash};
use plana_cooker::compression_cache::CompressionCache;
use plana_cooker::texture::{EncodedMip, Size, compress_mips};

fn image(width: u32, height: u32, seed: u8) -> EncodedMip {
    let bytes = (0..width * height * 4).map(|index| (index as u8).wrapping_mul(seed));
    EncodedMip {
        size: Size { width, height },
        bytes: bytes.collect(),
    }
}

fn files_in(folder: &Path) -> Vec<PathBuf> {
    let entries = fs::read_dir(folder).into_iter().flatten();
    entries.map(|entry| entry.unwrap().path()).collect()
}

#[test]
fn a_texture_from_the_cache_is_the_same_as_one_compressed_anew() {
    let folder = tempfile::tempdir().unwrap();
    let cache = CompressionCache::new(folder.path().join("compressed"));
    let folder = folder.path().join("compressed");
    let mips = [image(16, 8, 7), image(8, 4, 5), image(4, 2, 3)];
    for (count, format) in [(1, PixelFormat::Bc7Srgb), (2, PixelFormat::Bc5Unorm)] {
        let anew = compress_mips(&mips, format, None);
        assert_eq!(compress_mips(&mips, format, Some(&cache)), anew);
        assert_eq!(files_in(&folder).len(), count);
        assert_eq!(compress_mips(&mips, format, Some(&cache)), anew);
        assert_eq!(files_in(&folder).len(), count);
    }

    // Other pixels, and the same pixels in another shape, are other textures.
    let others = [[image(16, 8, 9)], [image(8, 16, 9)]];
    for other in &others {
        let anew = compress_mips(other, PixelFormat::Bc7Srgb, None);
        let cached = compress_mips(other, PixelFormat::Bc7Srgb, Some(&cache));
        assert_eq!(cached, anew);
    }
    assert_eq!(files_in(&folder).len(), 4);

    for file in files_in(&folder) {
        let mut bytes = fs::read(&file).unwrap();
        bytes[0] ^= 1;
        fs::write(&file, bytes).unwrap();
    }
    let anew = compress_mips(&mips, PixelFormat::Bc7Srgb, None);
    let cached = compress_mips(&mips, PixelFormat::Bc7Srgb, Some(&cache));
    assert_eq!(cached, anew);
}

#[test]
fn the_cache_keeps_what_was_needed_last() {
    let folder = tempfile::tempdir().unwrap();
    let cache = CompressionCache::new(folder.path().to_owned());
    let inputs = [0_u8, 1, 2].map(|index| content_hash(&[index]));
    for (age, input) in (1..).zip(inputs) {
        cache.keep(input, &[0; 1000]).unwrap();
        let file = File::options()
            .write(true)
            .open(folder.path().join(input.to_string()))
            .unwrap();
        file.set_modified(SystemTime::now() - Duration::from_hours(age))
            .unwrap();
    }
    assert!(cache.find(inputs[2]).is_some());
    cache.remove_oldest_beyond(2500);
    let is_kept = inputs.map(|input| cache.find(input).is_some());
    assert_eq!(is_kept, [true, false, true]);
}
