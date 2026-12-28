use plana_core::angle::{Degrees, Radians};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::random::RandomStream;
use plana_core::srgb;
use plana_core::string_id::StringId;
use plana_core::uuid::{NIL_TEXT, Uuid};

use crate::assert_near;

#[test]
fn passing_an_error_up_puts_each_callers_context_in_front_and_keeps_the_code() {
    let failed: Result<()> = Err(Error::new(ErrorCode::NotFound, "zero"));
    let error = failed
        .context("load 'door'")
        .context("scene 'lobby'")
        .unwrap_err();
    assert_eq!(
        (error.code, &*error.message),
        (ErrorCode::NotFound, "scene 'lobby': load 'door': zero")
    );
}

#[test]
fn a_uuid_is_the_same_for_the_same_seed_or_name() {
    assert_eq!(Uuid::parse(NIL_TEXT), None);
    assert!(Uuid::is_written_as(NIL_TEXT) && !Uuid::is_written_as("Lamp"));
    assert_eq!(Uuid::NIL.to_string(), NIL_TEXT);
    let first = Uuid::from_seed(0x1234, 1);
    assert_eq!(first, Uuid::from_seed(0x1234, 1));
    const COUNTER_MULTIPLIER: u64 = 0xD6E8_FEB8_6659_FD93;
    let colliding = 0x1234 ^ COUNTER_MULTIPLIER ^ COUNTER_MULTIPLIER.wrapping_mul(2);
    for (seed, counter) in [(0x1234, 2), (0x1235, 1), (colliding, 2)] {
        assert_ne!(Uuid::from_seed(seed, counter), first);
    }
    assert_ne!(Uuid::from_seed(0x1234, 1 + (1 << 32)).high, first.high);
    let text = first.to_string();
    assert_eq!(
        text.char_indices()
            .filter(|&(_, c)| c == '-')
            .map(|(at, _)| at)
            .collect::<Vec<_>>(),
        [8, 13, 18, 23]
    );
    assert_eq!((text.len(), Uuid::parse(&text)), (36, Some(first)));
    assert_eq!(Uuid::parse("not-a-valid-uuid"), None);
    assert_eq!(Uuid::from_name("scenes/a"), Uuid::from_name("scenes/a"));
    assert_ne!(Uuid::from_name("scenes/a"), Uuid::from_name("scenes/b"));
}

#[test]
fn random_numbers_follow_from_their_keys_and_stay_in_range() {
    let first = |keys: &[u64]| RandomStream::from_keys(keys).next_u64();
    assert_eq!(first(&[1, 42, 7]), first(&[1, 42, 7]));
    assert!(first(&[1, 42, 7]) != first(&[1, 43, 7]) && first(&[1, 42, 7]) != first(&[1, 7, 42]));
    // Levels that games keep depend on this number.
    assert_eq!(first(&[0]), 0xA706_DD2F_4D19_7E6F);
    let mut stream = RandomStream::from_keys(&[99]);
    for _ in 0..1000 {
        assert!((0.0..1.0).contains(&stream.next_f32()));
        assert!((-2.0..3.0).contains(&stream.next_f32_in(-2.0, 3.0)));
        assert!((1..=6).contains(&stream.next_i32_in(1, 6)));
    }
    assert_eq!((stream.next_i32_in(5, 5), stream.next_i32_in(5, 1)), (5, 5));
}

#[test]
fn a_string_id_keeps_its_text() {
    let jump = StringId::new("jump");
    assert_eq!(
        (jump, jump.text()),
        (StringId::new(&["ju", "mp"].concat()), "jump")
    );
    assert!(jump != StringId::new("Jump") && jump != StringId::default());
    assert_eq!(
        (StringId::new(""), StringId::default().text()),
        (StringId::default(), "")
    );
}

#[test]
fn every_srgb_byte_comes_back_from_linear_light() {
    for byte in 0..=255 {
        assert_eq!(srgb::linear_to_byte(srgb::byte_to_linear(byte)), byte);
    }
    assert_near(srgb::to_linear(0.5), 0.214_041, 1e-6);
    assert_eq!([-1.0, 2.0, f32::NAN].map(srgb::linear_to_byte), [0, 255, 0]);
    // As rounding the curve itself, also right beside the values where the byte changes.
    for step in 0..=200_000 {
        let linear = step as f32 / 200_000.0;
        assert_eq!(
            f32::from(srgb::linear_to_byte(linear)),
            (srgb::from_linear(linear) * 255.0).round(),
            "{linear}"
        );
    }
}

#[test]
fn degrees_and_radians_convert_only_into_each_other() {
    assert_near(Radians::from(Degrees(180.0)).0, std::f32::consts::PI, 1e-6);
    assert_near(Degrees::from(Radians(std::f32::consts::PI)).0, 180.0, 1e-5);
}
