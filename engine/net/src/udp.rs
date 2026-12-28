use std::io::{self, ErrorKind};
use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4, UdpSocket};

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use socket2::{Domain, Protocol, Socket, Type};

use crate::transport::{MAX_PACKET_BYTES, NetAddress, NetPacket, Transport};

pub const DEFAULT_NET_PORT: u16 = 7777;

const SOCKET_BUFFER_BYTES: usize = 1024 * 1024;
const LARGEST_UDP_PACKET_BYTES: usize = 64 * 1024;

/// IPv4 packets straight between two machines: the same local network, or a port opened by hand.
pub struct UdpTransport {
    socket: UdpSocket,
    port: u16,
    buffer: Vec<u8>,
}

impl UdpTransport {
    /// `from` is the address of this machine that others reach it by: `UNSPECIFIED` for all of them, for which Windows
    /// asks the person first, or `LOCALHOST` for programs of the same machine. Port 0 lets the system choose a free one.
    pub fn open(from: Ipv4Addr, port: u16) -> Result<Self> {
        let failed = |what: &str| {
            let what = what.to_owned();
            move |error: io::Error| {
                Error::new(ErrorCode::IoFailed, format!("{what} failed ({error})"))
            }
        };
        let socket = Socket::new(Domain::IPV4, Type::DGRAM, Some(Protocol::UDP))
            .map_err(failed("opening a UDP socket"))?;
        // The system may give less; a smaller buffer only loses packets sooner.
        _ = socket.set_recv_buffer_size(SOCKET_BUFFER_BYTES);
        _ = socket.set_send_buffer_size(SOCKET_BUFFER_BYTES);
        let local = SocketAddr::from((from, port));
        socket
            .bind(&local.into())
            .map_err(failed(&format!("taking UDP port {port}")))?;
        socket
            .set_nonblocking(true)
            .map_err(failed("setting up a UDP socket"))?;
        let socket = UdpSocket::from(socket);
        let bound = socket
            .local_addr()
            .map_err(failed("reading the UDP port"))?;
        Ok(Self {
            socket,
            port: bound.port(),
            buffer: vec![0; LARGEST_UDP_PACKET_BYTES],
        })
    }

    pub fn port(&self) -> u16 {
        self.port
    }

    /// "192.168.0.5", "192.168.0.5:7777" or "localhost". A host name is refused: looking it up would stop the game.
    pub fn parse_address(text: &str) -> Result<NetAddress> {
        let (ip, port) = match text.split_once(':') {
            Some((ip, port)) => (ip, port.parse().ok()),
            None => (text, Some(DEFAULT_NET_PORT)),
        };
        let ip = if ip == "localhost" {
            Some(Ipv4Addr::LOCALHOST)
        } else {
            ip.parse().ok()
        };
        match (ip, port) {
            (Some(ip), Some(port)) if port != 0 => Ok(to_net_address(SocketAddrV4::new(ip, port))),
            _ => bail!(
                "'{text}' is not an address such as 192.168.0.5 or 192.168.0.5:{DEFAULT_NET_PORT}"
            ),
        }
    }
}

/// Four bytes of the address and two of the port, in network order.
fn to_net_address(address: SocketAddrV4) -> NetAddress {
    let [a, b, c, d] = address.ip().octets();
    let [high, low] = address.port().to_be_bytes();
    NetAddress::new(&[a, b, c, d, high, low])
}

fn to_socket_address(address: &NetAddress) -> SocketAddrV4 {
    let &[a, b, c, d, high, low] = address.bytes() else {
        panic!("the address was not made by a UdpTransport");
    };
    SocketAddrV4::new(Ipv4Addr::new(a, b, c, d), u16::from_be_bytes([high, low]))
}

impl Transport for UdpTransport {
    fn send(&mut self, to: &NetAddress, bytes: &[u8]) {
        assert!(bytes.len() <= MAX_PACKET_BYTES);
        let to = to_socket_address(to);
        // A packet the system does not take is a lost packet, which the connection above handles anyway.
        if let Err(error) = self.socket.send_to(bytes, to) {
            log::debug!("A packet to {to} was not taken by the system: {error}");
        }
    }

    fn receive(&mut self) -> Option<NetPacket> {
        loop {
            match self.socket.recv_from(&mut self.buffer) {
                Ok((size, SocketAddr::V4(from))) => {
                    return Some(NetPacket {
                        from: to_net_address(from),
                        bytes: self.buffer[..size].to_vec(),
                    });
                }
                Ok((_, SocketAddr::V6(_))) => {}
                // Windows says this once for each packet to a machine that closed its port.
                Err(error) if error.kind() == ErrorKind::ConnectionReset => {}
                Err(_) => return None,
            }
        }
    }

    fn describe_address(&self, address: &NetAddress) -> String {
        to_socket_address(address).to_string()
    }
}
