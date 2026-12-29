//! Videos that a person gives, seen as pictures.

use base64::Engine as _;
use base64::engine::general_purpose::STANDARD;
use plana_core::json::Json;
use plana_core::json_object;
use plana_pictures::file::decode_png;
use plana_platform::process::find_executable_on_path;
use plana_render::Picture;

use crate::imports::Session;
use crate::run_cooker;

const RED: [u8; 3] = [255, 0, 0];
const GREEN: [u8; 3] = [0, 255, 0];
const BLUE: [u8; 3] = [0, 0, 255];

/// 320x160 H.264: a second each of red, green and blue, at 10 frames a second. Made with
/// `ffmpeg -f lavfi -i "color=c=0xFF0000:s=320x160:r=10:d=1" -f lavfi -i "color=c=0x00FF00:s=320x160:r=10:d=1"`
/// `-f lavfi -i "color=c=0x0000FF:s=320x160:r=10:d=1" -filter_complex`
/// `"[0:v][1:v][2:v]concat=n=3:v=1,scale=out_color_matrix=bt709:out_range=tv,format=yuv420p[v]" -map "[v]"`
/// `-colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:v libx264 -movflags +faststart three_colors.mp4`.
const THREE_COLORS: &[u8] = include_bytes!("three_colors.mp4");
/// The same as a phone held upright films it: `ffmpeg -display_rotation 90 -i three_colors.mp4 -c copy`.
const UPRIGHT: &[u8] = include_bytes!("three_colors_upright.mp4");

/// `None` where nothing decodes videos.
fn open(video: &[u8]) -> Option<(Session, String)> {
    if !cfg!(windows) && find_executable_on_path("ffmpeg").is_none() {
        println!("SKIP: ffmpeg is not here");
        return None;
    }
    let session = Session::new();
    let file = session.downloads.path().join("a film.mp4");
    std::fs::write(&file, video).unwrap();
    Some((session, file.to_string_lossy().into_owned()))
}

fn picture(answer: &Json) -> Picture {
    let png = STANDARD.decode(answer["png_base64"].as_str().unwrap());
    decode_png(&png.unwrap()).unwrap()
}

/// In the middle of each still.
#[track_caller]
fn assert_colors(answer: &Json, expected: &[[u8; 3]]) {
    let sheet = picture(answer);
    let [width, height] = ["cell_width", "cell_height"].map(|key| answer[key].as_u32().unwrap());
    let stills = answer["stills"].elements();
    assert_eq!(stills.len(), expected.len(), "{stills:?}");
    for (still, expected) in stills.iter().zip(expected) {
        let [column, row] = ["column", "row"].map(|key| still[key].as_u32().unwrap());
        let (x, y) = (column * width + width / 2, row * height + height / 2);
        let pixel = sheet.rgba8.as_chunks::<4>().0[(y * sheet.width + x) as usize];
        let is_near = |(value, expected): (&u8, &u8)| value.abs_diff(*expected) < 40;
        assert!(
            pixel.iter().zip(expected).all(is_near),
            "{still:?} is {pixel:?} and not {expected:?}"
        );
    }
}

#[test]
fn an_agent_sees_stills_of_a_video_and_a_part_of_it_closer() {
    let Some((mut session, path)) = open(THREE_COLORS) else {
        return;
    };
    let whole = json_object! { "path": path.clone(), "still_count": 6 };
    let whole = session.call("video_read", whole).unwrap();
    assert_colors(&whole, &[RED, RED, GREEN, GREEN, BLUE, BLUE]);
    assert!((whole["duration_sec"].as_f64().unwrap() - 3.0).abs() < 0.05);
    assert!((whole["stills"].elements()[1]["at_sec"].as_f64().unwrap() - 0.75).abs() < 0.05);
    assert_eq!(picture(&whole).width, 3 * 320);

    let part = json_object! { "path": path, "from_sec": 1.0, "to_sec": 2.0, "still_count": 1 };
    let part = session.call("video_read", part).unwrap();
    assert_colors(&part, &[GREEN]);
    assert_eq!((picture(&part).width, picture(&part).height), (320, 160));
}

#[test]
fn a_video_of_a_phone_held_upright_stands_upright() {
    let Some((mut session, path)) = open(UPRIGHT) else {
        return;
    };
    let seen = json_object! { "path": path, "still_count": 1 };
    let seen = session.call("video_read", seen).unwrap();
    assert_colors(&seen, &[GREEN]);
    assert_eq!((picture(&seen).width, picture(&seen).height), (160, 320));
}

#[test]
fn the_command_line_takes_a_relative_path() {
    if open(THREE_COLORS).is_none() {
        return;
    }
    let args = "--input tests/all/three_colors.mp4 --list-stills 1 --largest-still 320 160";
    let args: Vec<_> = args.split(' ').collect();
    assert_eq!(run_cooker(&args), 0);
}

#[test]
fn what_is_not_a_video_is_refused_with_the_reason() {
    let Some((mut session, path)) = open(b"no video") else {
        return;
    };
    let mut refusal = |params: Json| session.call("video_read", params).unwrap_err().message;
    let broken = refusal(json_object! { "path": path.clone() });
    assert!(broken.contains("a film.mp4"), "{broken}");
    let missing = refusal(json_object! { "path": "capture/none.mp4" });
    assert!(missing.contains("capture/none.mp4"), "{missing}");

    std::fs::write(&path, THREE_COLORS).unwrap();
    let late = refusal(json_object! { "path": path, "from_sec": 5.0 });
    assert!(late.contains("s long"), "{late}");
}
