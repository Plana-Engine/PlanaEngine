use bytemuck::{Pod, Zeroable};
use plana_core::angle::Degrees;
use plana_core::asset_path::PrefabPath;
use plana_core::bits::{BitReader, BitWriter, Packed, bits_for};
use plana_core::bytes::{read_pod, read_pods};
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::random::RandomStream;
use plana_core::reflect::FieldDecider;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_core::{NamedEnum, Reflect};

#[test]
fn a_reader_reads_back_what_a_writer_wrote() {
    const SIGNED: [i64; 7] = [0, 1, -1, 12345, -12345, i64::MAX, i64::MIN];
    let mut inner = BitWriter::default();
    inner.write_bits(0b10110, 5);
    inner.write_text("프라나");
    let mut writer = BitWriter::default();
    writer.write_bool(true);
    writer.write_bits(u64::MAX, 64);
    SIGNED.iter().for_each(|&value| writer.write_signed(value));
    writer.write_unsigned(u64::MAX);
    writer.append(inner.bytes(), inner.bit_count());
    writer.write_bits(5, 3);

    let mut reader = BitReader::new(writer.bytes());
    assert_eq!(
        (reader.read_bool(), reader.read_bits(64)),
        (Some(true), Some(u64::MAX))
    );
    for value in SIGNED {
        assert_eq!(reader.read_signed(), Some(value));
    }
    assert_eq!(
        (reader.read_unsigned(), reader.read_bits(5)),
        (Some(u64::MAX), Some(0b10110))
    );
    assert_eq!(reader.read_text(100).as_deref(), Some("프라나"));
    assert_eq!(reader.read_bits(3), Some(5));
}

#[test]
fn small_numbers_take_few_bits() {
    let mut writer = BitWriter::default();
    writer.write_signed(-3);
    assert_eq!(writer.bit_count(), 5);
    assert_eq!([0, 1, 256].map(bits_for), [0, 1, 9]);
}

#[test]
fn a_reader_fails_for_good_on_bytes_that_end_early_or_lie_about_a_length() {
    let mut writer = BitWriter::default();
    writer.write_unsigned(1_000_000);
    let mut long_text = BitReader::new(writer.bytes());
    assert_eq!(
        (long_text.read_text(2_000_000), long_text.read_bits(1)),
        (None, None)
    );
    let mut above_max = BitReader::new(writer.bytes());
    assert_eq!(
        (above_max.read_unsigned_to(10), above_max.read_bits(1)),
        (None, None)
    );
    let mut never_stops = BitReader::new(&[0xFF; 64]);
    assert_eq!(
        (never_stops.read_unsigned(), never_stops.read_bits(1)),
        (None, None)
    );
}

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Mood {
    #[default]
    Calm,
    Angry,
    Afraid,
}

fn send<T: Packed>(value: &T, precision: f64) -> Option<T> {
    let mut writer = BitWriter::default();
    value.pack(&mut writer, precision);
    let mut reader = BitReader::new(writer.bytes());
    let received = T::unpack(&mut reader, precision);
    assert!(reader.bits_left() < 8);
    received
}

#[track_caller]
fn comes_back<T: Packed + PartialEq + std::fmt::Debug>(value: T) {
    assert_eq!(send(&value, 0.0).as_ref(), Some(&value));
}

#[test]
fn values_come_back_from_their_packed_form() {
    comes_back(true);
    comes_back(i32::MIN);
    comes_back(u64::MAX);
    comes_back(0.1_f32);
    comes_back(-1.0e300_f64);
    comes_back(Degrees(33.3));
    comes_back(Vec3::new(1.0, -2.5, 1.0e-20));
    comes_back("문을 연다".to_owned());
    comes_back(StringId::new("Wave"));
    comes_back(StringId::default());
    comes_back(Mood::Afraid);
    comes_back(Mood::Angry);
    comes_back(None::<i32>);
    comes_back(Some(-3));
    comes_back(vec![1, 2, 3]);
    comes_back(Uuid::default());
    comes_back(Uuid { high: 5, low: 9 });
    comes_back(PrefabPath::new("game://prefabs/crate.prefab.json"));
}

#[test]
fn a_rounded_number_stays_within_half_a_step() {
    let far = WorldPosition::new(123_456.789_49, -0.000_49, 3.0);
    let off = send(&far, 0.001).unwrap().offset_from(far);
    assert!(
        off.x.abs() < 0.000_51 && off.y.abs() < 0.000_51 && off.z.abs() < 1.0e-9,
        "{off:?}"
    );
}

#[test]
fn rotations_come_back_turning_the_same_way() {
    let mut random = RandomStream::new(7);
    for _ in 0..500 {
        let rotation =
            Quat::from_array(std::array::from_fn(|_| random.next_f32_in(-1.0, 1.0))).normalize();
        let received = send(&rotation, 0.0005).unwrap();
        assert!(
            received.dot(rotation).abs() > 0.99999,
            "{received:?} for {rotation:?}"
        );
    }
    assert_eq!(send(&Quat::IDENTITY, 0.0005), Some(Quat::IDENTITY));
}

#[test]
fn a_made_up_value_is_refused() {
    fn refuses<T: Packed>() -> bool {
        T::unpack(&mut BitReader::new(&[0xFF; 16]), 0.0).is_none()
    }
    assert!(refuses::<Mood>() && refuses::<f32>() && refuses::<u8>() && refuses::<Quat>());
    assert!(refuses::<String>() && refuses::<Vec<i32>>());
}

#[derive(Clone, Debug, Reflect)]
struct Sample {
    #[field(replicated, default = 100.0)]
    health_points: f32,
    #[field(replicated(owner, precision = 0.001))]
    position: WorldPosition,
    local: i32,
}

#[test]
fn a_replicated_field_travels_and_the_others_do_not() {
    let info = Sample::info();
    assert!(info.has_replicated_field());
    assert!(info.find_field("Local").unwrap().replication.is_none());
    let index = info
        .fields
        .iter()
        .position(|field| field.key == "Position")
        .unwrap();
    let replication = info.fields[index].replication.unwrap();
    assert_eq!(
        (replication.decided_by, replication.precision),
        (FieldDecider::Owner, 0.001)
    );

    let source = Sample {
        health_points: 3.0,
        position: WorldPosition::new(4.0, 5.0, 6.0),
        local: 1,
    };
    let mut writer = BitWriter::default();
    source.pack_field(index, &mut writer);
    let mut target = Sample::default();
    target
        .unpack_field(index, &mut BitReader::new(writer.bytes()))
        .unwrap();
    assert_eq!(target.position, source.position);
    assert_eq!((target.health_points, target.local), (100.0, 0));
}

#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
struct Pair {
    first: u32,
    second: [u16; 2],
}

#[test]
fn a_plain_value_is_read_at_an_offset_and_refused_past_the_end() {
    let written = Pair {
        first: 0x0102_0304,
        second: [7, 9],
    };
    let bytes = [&[0xAA, 0xBB], bytemuck::bytes_of(&written)].concat();
    assert_eq!(read_pod(&bytes, 2), Some(written));
    assert_eq!(read_pod(&bytes, 0), Some(0xBBAA_u16));
    assert_eq!(read_pod::<Pair>(&bytes, 3), None);
    assert_eq!(read_pod(&bytes, bytes.len() - 1), bytes.last().copied());
    for past in [bytes.len(), bytes.len() + 5, usize::MAX] {
        assert_eq!(read_pod::<u8>(&bytes, past), None);
    }
}

#[test]
fn a_row_of_plain_values_is_read_whole_or_not_at_all() {
    let bytes = bytemuck::cast_slice(&[1_u32, 2, u32::MAX]);
    let read = |offset, count| read_pods::<u32>(bytes, offset, count);
    assert_eq!(read(0, 3), Some(vec![1, 2, u32::MAX]));
    assert_eq!(read(4, 2), Some(vec![2, u32::MAX]));
    assert_eq!((read(0, 0), read(12, 0)), (Some(vec![]), Some(vec![])));
    assert_eq!(
        [read(4, 3), read(13, 0), read(0, usize::MAX)],
        [None, None, None]
    );
}
