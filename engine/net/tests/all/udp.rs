use std::net::Ipv4Addr;
use std::time::{Duration, Instant};

use plana_net::connections::ConnectionsConfig;
use plana_net::udp::UdpTransport;
use plana_net::{Connections, Transport};

fn open_here(port: u16) -> plana_core::error::Result<UdpTransport> {
    UdpTransport::open(Ipv4Addr::LOCALHOST, port)
}

#[test]
fn an_address_is_an_ipv4_number_with_or_without_a_port() {
    let transport = open_here(0).unwrap();
    let read = |text: &str| {
        let address = UdpTransport::parse_address(text).ok()?;
        Some(transport.describe_address(&address))
    };
    for (text, address) in [
        ("192.168.0.5:1234", "192.168.0.5:1234"),
        ("10.0.0.7", "10.0.0.7:7777"),
        ("localhost:80", "127.0.0.1:80"),
    ] {
        assert_eq!(read(text).as_deref(), Some(address));
    }
    for wrong in [
        "",
        "1.2.3",
        "1.2.3.4.5",
        "1.2.3.256",
        "1.2.3.4:",
        "1.2.3.4:0",
        "1.2.3.4:70000",
        "example.com",
        "1..2.3",
    ] {
        assert_eq!(read(wrong), None, "{wrong}");
    }
}

#[test]
fn two_machines_talk_over_real_udp() {
    let host_transport = open_here(0).unwrap();
    let address = format!("localhost:{}", host_transport.port());
    let mut host = Connections::new(
        Box::new(host_transport),
        ConnectionsConfig {
            max_incoming: 1,
            ..ConnectionsConfig::default()
        },
    );
    let mut client = Connections::new(
        Box::new(open_here(0).unwrap()),
        ConnectionsConfig::default(),
    );
    let id = client.connect(UdpTransport::parse_address(&address).unwrap());

    let sent = vec![42; 100_000];
    let mut has_sent = false;
    let clock = Instant::now();
    while clock.elapsed() < Duration::from_secs(20) {
        for machine in [&mut host, &mut client] {
            machine.receive(clock.elapsed().as_secs_f64());
            machine.send(clock.elapsed().as_secs_f64());
        }
        if let Some(open) = client.get_mut(id).filter(|_| !has_sent) {
            open.send_message(&sent);
            has_sent = true;
        }
        for each in host.list() {
            if let Some(received) = host.get_mut(each).unwrap().take_message() {
                assert!(received == sent);
                return;
            }
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    panic!("the message did not arrive");
}

#[test]
fn a_udp_port_that_is_taken_is_an_error_that_names_it() {
    let port = open_here(0).unwrap().port();
    let _first = open_here(port).unwrap();
    let second = open_here(port).err().unwrap();
    assert!(second.message.contains(&port.to_string()));
}

/// Windows reports a packet to a closed port at the next read.
#[test]
fn packets_still_arrive_after_one_went_to_a_closed_port() {
    let mut here = open_here(0).unwrap();
    let mut other = open_here(0).unwrap();
    let local = |port| UdpTransport::parse_address(&format!("localhost:{port}")).unwrap();
    let closed = local(open_here(0).unwrap().port());
    for _ in 0..3 {
        here.send(&closed, b"anyone?");
    }
    other.send(&local(here.port()), b"hello");
    let clock = Instant::now();
    let received = loop {
        if let Some(packet) = here.receive() {
            break packet;
        }
        assert!(clock.elapsed() < Duration::from_secs(10));
        std::thread::sleep(Duration::from_millis(1));
    };
    assert_eq!(received.bytes, b"hello");
}
