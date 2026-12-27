//! The mixer as a program that tools/compare/cpp/audio.cpp can be compared with: a script of commands in, the mixed
//! samples and the state of the streams out.

use std::collections::BTreeMap;
use std::str::{FromStr, SplitAsciiWhitespace};
use std::sync::Arc;

use plana_audio::{AudioEngine, HeadphoneFilters, Sound, SoundCategory, SpatialMix};
use plana_core::math::Vec3;
use plana_core::reflect::NamedEnum;

fn next<T: FromStr>(words: &mut SplitAsciiWhitespace) -> T {
    let word = words.next().expect("a script with whole commands");
    word.parse().ok().expect(word)
}

fn next_category(words: &mut SplitAsciiWhitespace) -> SoundCategory {
    SoundCategory::ALL[next::<usize>(words)].1
}

/// `<headphone filters> <script> <samples out>`
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let paths: Vec<String> = std::env::args().skip(1).collect();
    let filters = HeadphoneFilters::parse(&std::fs::read(&paths[0])?)?;
    let script = std::fs::read_to_string(&paths[1])?;
    let mut engine = AudioEngine::new(Some(filters));
    let mut streams = BTreeMap::new();
    let mut samples: Vec<u8> = Vec::new();
    let mut words = script.split_ascii_whitespace();
    while let Some(command) = words.next() {
        let words = &mut words;
        match command {
            "mix" => {
                let mixed = engine.mix(next(words)).as_flattened();
                samples.extend(mixed.iter().flat_map(|sample| sample.to_le_bytes()));
                for (id, &stream) in &streams {
                    println!(
                        "{id} {} {} {}",
                        engine.stream_cursor_frames(stream),
                        engine.stream_length_frames(stream),
                        u8::from(engine.is_at_end(stream)),
                    );
                }
                println!("clock {}", engine.clock_frames());
            }
            "open" => {
                let id: i32 = next(words);
                let category = next_category(words);
                let path: String = next(words);
                let sound = Arc::new(Sound::parse(std::fs::read(&path)?)?);
                streams.insert(id, engine.open_stream(&sound, category, &path)?);
            }
            "category" => engine.set_category_gain(next_category(words), next(words)),
            "master" => engine.set_master_gain(next(words)),
            "headphones" => engine.set_headphones(next::<u8>(words) != 0),
            "reverb" => engine.set_effects_reverb(next(words), next(words)),
            _ => {
                let id: i32 = next(words);
                let stream = streams[&id];
                match command {
                    "play" => engine.play(stream, next(words)),
                    "pause" => engine.pause(stream),
                    "seek" => engine.seek_to_frame(stream, next(words)),
                    "set" => engine.set_stream_mix(
                        stream,
                        SpatialMix {
                            gain: next(words),
                            direction: Vec3::new(next(words), next(words), next(words)),
                        },
                    ),
                    "low_pass" => engine.set_stream_low_pass(stream, next(words)),
                    "effects" => engine.set_stream_through_effects(stream),
                    "loop" => engine.set_stream_looping(stream, true),
                    "close" => {
                        engine.close_stream(stream);
                        streams.remove(&id);
                    }
                    _ => panic!("unknown command {command}"),
                }
            }
        }
    }
    std::fs::write(&paths[2], samples)?;
    Ok(())
}
