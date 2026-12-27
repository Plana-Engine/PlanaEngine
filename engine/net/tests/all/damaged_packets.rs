use plana_core::bits::{BitReader, BitWriter};
use plana_core::random::RandomStream;
use plana_net::Connection;

use crate::random_bytes;

#[test]
fn a_connection_survives_packets_with_changed_bits() {
    let mut random = RandomStream::new(5);
    let mut understood = 0;
    for round in 0..5000 {
        let mut sender = Connection::new(0.0);
        let mut receiver = Connection::new(0.0);
        sender.send_message(&random_bytes(3000, round));
        sender.send_state(&random_bytes(40, round));
        sender.advance(0.1);
        for mut bytes in sender.take_packets() {
            for _ in 0..random.next_i32_in(1, 4) {
                // Most of what can go wrong is in the header.
                let at = random.next_u64() as usize % bytes.len().min(24);
                bytes[at] ^= 1 << (random.next_u64() % 8);
            }
            let read = receiver.receive_packet(&mut BitReader::new(&bytes), bytes.len());
            understood += u32::from(read.is_some());
        }
        while let Some(message) = receiver.take_message() {
            assert!(message.len() <= 3000);
        }
        receiver.advance(0.2);
        assert!(receiver.take_packets().len() < 10);
    }
    assert!(understood > 1000);
}

#[test]
fn numbers_at_the_edge_of_their_range_are_refused() {
    let packet = |number: u64, stream_offset: Option<u64>| {
        let mut writer = BitWriter::default();
        writer.write_bits(number, 32);
        writer.write_bits(0, 32); // acknowledges nothing
        writer.write_bool(false);
        writer.write_bool(true);
        writer.write_bool(false); // no state
        writer.write_bool(stream_offset.is_some());
        if let Some(offset) = stream_offset {
            writer.write_unsigned(offset);
            writer.write_unsigned(3);
            writer.write_bytes(&[1, 2, 3]);
        }
        writer.into_bytes()
    };
    for (number, offset, is_understood) in [
        (1, None, true),
        (0, None, false),
        (u32::MAX.into(), None, true),
        (1, Some(u64::MAX), false),
        (1, Some(200_000), true),
    ] {
        let bytes = packet(number, offset);
        let mut receiver = Connection::new(0.0);
        let read = receiver.receive_packet(&mut BitReader::new(&bytes), bytes.len());
        assert_eq!(read.is_some(), is_understood, "{number} {offset:?}");
        receiver.advance(1.0);
    }
}
