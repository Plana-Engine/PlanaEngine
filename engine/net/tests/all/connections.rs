use std::collections::BTreeSet;

use plana_core::bits::BitReader;
use plana_core::random::RandomStream;
use plana_net::connection::MAX_STATE_BYTES;
use plana_net::connections::{ConnectionEvent, ConnectionsConfig};
use plana_net::line::LineConditions;
use plana_net::loopback::{LoopbackNetwork, LoopbackTransport};
use plana_net::{CloseReason, Connection, Connections, Transport};

use crate::{TICK_SEC, bad_line, random_bytes};

/// One machine that accepts and one that connects.
struct TwoMachines {
    network: LoopbackNetwork,
    host_transport: LoopbackTransport,
    client_transport: LoopbackTransport,
    host: Connections,
    client: Connections,
}

fn accepting(transport: &LoopbackTransport, max_incoming: usize) -> Connections {
    let config = ConnectionsConfig {
        max_incoming,
        ..ConnectionsConfig::default()
    };
    Connections::new(Box::new(transport.clone()), config)
}

fn step(network: &LoopbackNetwork, machines: &mut [&mut Connections]) {
    network.advance_time(TICK_SEC);
    for machine in machines {
        machine.receive(network.now_sec());
        machine.send(network.now_sec());
    }
}

impl TwoMachines {
    fn new(options: LineConditions, max_incoming: usize) -> Self {
        let network = LoopbackNetwork::new(options);
        let host_transport = network.make_transport();
        let client_transport = network.make_transport();
        Self {
            host: accepting(&host_transport, max_incoming),
            client: accepting(&client_transport, 0),
            network,
            host_transport,
            client_transport,
        }
    }
    fn connected(options: LineConditions) -> Self {
        let mut two = Self::new(options, 1);
        let id = two.client.connect(two.host_transport.address());
        for _ in 0..600 {
            if two.client.get(id).is_some() {
                break;
            }
            two.step(1);
        }
        assert!(two.client.get(id).is_some());
        assert_eq!(two.host.list().len(), 1);
        two
    }

    fn step(&mut self, frames: u32) {
        for _ in 0..frames {
            step(&self.network, &mut [&mut self.host, &mut self.client]);
        }
    }
    fn at_host(&mut self) -> &mut Connection {
        only(&mut self.host)
    }
    fn at_client(&mut self) -> &mut Connection {
        only(&mut self.client)
    }
}

fn only(machine: &mut Connections) -> &mut Connection {
    let id = machine.list()[0];
    machine.get_mut(id).unwrap()
}

fn close_reason_of(machine: &mut Connections) -> Option<CloseReason> {
    let events = machine.take_events();
    events.iter().rev().find_map(|event| match event {
        ConnectionEvent::Closed(_, reason) => Some(*reason),
        ConnectionEvent::Opened(_) => None,
    })
}

#[test]
fn messages_of_any_size_arrive_whole_and_in_order_over_a_bad_line() {
    for seed in 1..=3 {
        let mut two = TwoMachines::connected(bad_line(seed));
        let sent: Vec<_> = [5, 0, 300_000, 1, 2000]
            .map(|size| random_bytes(size, seed + size as u64))
            .into();
        for message in &sent {
            two.at_host().send_message(message);
            two.at_client().send_message(message);
        }
        let mut at_client = Vec::new();
        let mut at_host = Vec::new();
        for _ in 0..60 * 60 {
            two.step(1);
            at_client.extend(std::iter::from_fn(|| two.at_client().take_message()));
            at_host.extend(std::iter::from_fn(|| two.at_host().take_message()));
            if at_client.len() == sent.len() && at_host.len() == sent.len() {
                break;
            }
        }
        assert!(at_client == sent, "seed {seed}");
        assert!(at_host == sent, "seed {seed}");
        assert!(two.at_host().stats().lost_packets > 0);
    }
}

#[test]
fn the_sender_hears_once_about_each_state_and_never_that_a_lost_one_arrived() {
    let mut two = TwoMachines::connected(bad_line(7));
    let mut sent = BTreeSet::new();
    let mut received = BTreeSet::new();
    let mut said_to_arrive = BTreeSet::new();
    let mut said_lost = BTreeSet::new();
    let state = random_bytes(MAX_STATE_BYTES, 3);
    for frame in 0..720 {
        if frame < 600 {
            sent.insert(two.at_host().send_state(&state));
        }
        two.step(1);
        for each in two.at_client().take_states() {
            assert!(received.insert(each.packet_number));
        }
        for delivery in two.at_host().take_state_deliveries() {
            let said = if delivery.arrived {
                &mut said_to_arrive
            } else {
                &mut said_lost
            };
            assert!(said.insert(delivery.packet_number));
        }
    }
    assert_eq!(said_to_arrive.len() + said_lost.len(), sent.len());
    assert!(said_to_arrive.is_disjoint(&said_lost));
    assert!(said_to_arrive.is_subset(&received));
    assert!(said_lost.len() > 30);
    assert!(said_to_arrive.len() > 400);
}

#[test]
fn a_large_message_uses_the_line_and_does_not_wait_for_each_packet() {
    let mut two = TwoMachines::connected(LineConditions {
        latency_sec: 0.05,
        ..LineConditions::default()
    });
    let sent = random_bytes(4 * 1024 * 1024, 11);
    two.at_host().send_message(&sent);
    // 256 KB every round trip of 0.1 s would be 1.6 s.
    let received = (0..60 * 5).find_map(|_| {
        two.step(1);
        two.at_client().take_message()
    });
    assert!(received.is_some_and(|message| message == sent));
}

#[test]
fn the_other_side_hears_that_a_connection_was_closed() {
    let mut two = TwoMachines::connected(LineConditions::default());
    two.client.close_all(CloseReason::Left);
    two.step(2);
    assert_eq!(close_reason_of(&mut two.host), Some(CloseReason::Left));
    assert_eq!(two.host.list(), []);
}

#[test]
fn silence_ends_a_connection_after_a_while() {
    let mut two = TwoMachines::connected(LineConditions::default());
    two.network.set_conditions(LineConditions {
        loss_rate: 1.0,
        ..LineConditions::default()
    });
    two.step(60 * 14);
    assert_eq!(two.host.list().len(), 1);
    two.step(60 * 2);
    for machine in [&mut two.host, &mut two.client] {
        assert_eq!(close_reason_of(machine), Some(CloseReason::TimedOut));
    }
}

#[test]
fn connecting_to_a_machine_that_takes_nobody_gets_no_answer() {
    let mut two = TwoMachines::new(LineConditions::default(), 0);
    two.client.connect(two.host_transport.address());
    two.step(60 * 6);
    assert_eq!(
        close_reason_of(&mut two.client),
        Some(CloseReason::NoAnswer)
    );
}

#[test]
fn a_full_host_says_so() {
    let mut two = TwoMachines::connected(LineConditions::default());
    let mut third = accepting(&two.network.make_transport(), 0);
    third.connect(two.host_transport.address());
    for _ in 0..30 {
        step(
            &two.network,
            &mut [&mut third, &mut two.host, &mut two.client],
        );
    }
    assert_eq!(close_reason_of(&mut third), Some(CloseReason::Full));
    assert_eq!(two.host.list().len(), 1);
}

#[test]
fn a_machine_that_stood_still_for_a_while_keeps_its_connections() {
    let mut two = TwoMachines::connected(LineConditions::default());
    two.network.advance_time(60.0);
    two.step(10);
    assert_eq!(two.host.list().len(), 1);
    assert_eq!(two.client.list().len(), 1);
}

#[test]
fn a_program_that_starts_again_at_the_same_address_replaces_its_old_connection() {
    let mut two = TwoMachines::connected(LineConditions::default());
    let old = two.host.list();
    two.host.take_events();
    let mut restarted = accepting(&two.client_transport, 0);
    restarted.connect(two.host_transport.address());
    for _ in 0..30 {
        step(&two.network, &mut [&mut two.host, &mut restarted]);
    }
    assert_eq!(two.host.list().len(), 1);
    assert_ne!(two.host.list(), old);
    assert_eq!(restarted.list().len(), 1);
    assert_eq!(close_reason_of(&mut two.host), Some(CloseReason::Left));
}

#[test]
fn made_up_packets_open_and_break_nothing() {
    let mut two = TwoMachines::connected(LineConditions::default());
    let mut stranger = two.network.make_transport();
    let mut random = RandomStream::new(99);
    let host = two.host_transport.address();
    for _ in 0..5000 {
        let size = random.next_i32_in(0, 200) as usize;
        let mut bytes = random_bytes(size, random.next_u64());
        if let Some(kind) = bytes.first_mut() {
            *kind = random.next_i32_in(0, 6) as u8;
        }
        // From a stranger, and from the client's own address without knowing the connection's token.
        stranger.send(&host, &bytes);
        two.client_transport.send(&host, &bytes);
    }
    two.step(10);
    assert_eq!(two.host.list().len(), 1);
    assert_eq!(close_reason_of(&mut two.host), None);
}

/// The way to the other machine becomes 0.15 s long from one moment to the next, and loses nothing.
#[test]
fn a_way_that_gets_longer_is_not_taken_for_loss_for_ever() {
    let mut ends = [Connection::new(0.0), Connection::new(0.0)];
    let mut on_the_way: Vec<(f64, usize, Vec<u8>)> = Vec::new();
    let sent = vec![7; 1_000_000];
    let mut received = None;
    let (mut arrived_before, mut arrived_after) = (0, 0);
    const SLOWER_FROM: u32 = 300;
    for frame in 0..60 * 60 {
        let now_sec = f64::from(frame) * TICK_SEC;
        let latency_sec = if frame < SLOWER_FROM { 0.01 } else { 0.15 };
        for at in 0..2 {
            let due = |packet: &mut (f64, usize, Vec<u8>)| packet.1 == at && packet.0 <= now_sec;
            for (_, _, bytes) in on_the_way.extract_if(.., due).collect::<Vec<_>>() {
                let mut reader = BitReader::new(&bytes);
                ends[at].receive_packet(&mut reader, bytes.len()).unwrap();
            }
            _ = ends[at].take_states();
            received = ends[at].take_message().or(received);
            if at == 0 {
                for delivery in ends[0].take_state_deliveries() {
                    if frame < SLOWER_FROM {
                        arrived_before += u32::from(delivery.arrived);
                    } else if frame > SLOWER_FROM + 600 {
                        arrived_after += u32::from(delivery.arrived);
                    }
                }
                ends[0].send_state(&[1, 2, 3]);
                if frame == SLOWER_FROM + 600 {
                    ends[0].send_message(&sent);
                }
            }
            ends[at].advance(now_sec);
            for bytes in ends[at].take_packets() {
                on_the_way.push((now_sec + latency_sec, 1 - at, bytes));
            }
        }
    }
    assert!(arrived_before > 200);
    assert!(
        arrived_after > 1000,
        "{arrived_after} states said to arrive"
    );
    assert!(received.is_some_and(|message| message == sent));
}

#[test]
fn a_line_made_worse_at_one_machine_is_worse_both_ways_until_it_is_mended() {
    let mut two = TwoMachines::connected(LineConditions::default());
    let mut talk = |line| {
        two.host.set_line_conditions(line);
        let lost_before = two.at_client().stats().lost_packets;
        for number in 0..=255 {
            two.at_client().send_message(&[number]);
            two.step(4);
        }
        two.step(120);
        let received: Vec<_> = std::iter::from_fn(|| two.at_host().take_message()).collect();
        assert!(received.iter().map(|message| message[0]).eq(0..=255));
        let stats = two.at_client().stats();
        let lost = stats.lost_packets - lost_before;
        (stats.round_trip.unwrap().smoothed_sec, lost)
    };
    let (good_sec, lost) = talk(LineConditions::default());
    assert_eq!(lost, 0);
    let (worse_sec, lost) = talk(LineConditions {
        latency_sec: 0.05,
        loss_rate: 0.1,
        ..LineConditions::default()
    });
    let added_sec = worse_sec - good_sec;
    assert!((0.08..0.15).contains(&added_sec), "{added_sec}");
    assert!(lost > 10);
    let (mended_sec, lost) = talk(LineConditions::default());
    assert!((mended_sec - good_sec).abs() < 0.02, "{mended_sec}");
    assert!(lost < 5, "{lost}");
}

#[test]
fn a_goodbye_does_not_wait_on_a_slow_line() {
    let mut two = TwoMachines::connected(LineConditions::default());
    two.host.set_line_conditions(LineConditions {
        latency_sec: 1.0,
        ..LineConditions::default()
    });
    two.host.close_all(CloseReason::Left);
    // The host is gone, so nobody advances its line any more.
    step(&two.network, &mut [&mut two.client]);
    assert_eq!(close_reason_of(&mut two.client), Some(CloseReason::Left));
}
