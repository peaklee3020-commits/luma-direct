//! Optional, address-only STUN Binding. The caller owns the server choice
//! and lends the bound socket exclusively before peer traffic starts.
//! A mapping is a routing hint, never proof of the remote endpoint.
use ring::rand::{SecureRandom, SystemRandom};
use std::{
    net::{Ipv4Addr, SocketAddr, SocketAddrV4},
    time::Duration,
};
use tokio::time::{timeout_at, Instant};

const COOKIE: u32 = 0x2112_a442;
const HEADER: usize = 20;
const MAX_REPLY: usize = 1200;

pub(super) fn public(peer: SocketAddrV4) -> bool {
    let ip = peer.ip();
    peer.port() != 0
        && !ip.is_private()
        && !ip.is_loopback()
        && !ip.is_link_local()
        && !ip.is_documentation()
        && !crate::lan::shared_space(*ip)
        // This network, special-purpose protocol assignments, deprecated
        // relay anycast, benchmarking, multicast and reserved space.
        && !matches!(ip.octets(),
            [0 | 224..=255, ..]
            | [192, 0, 0, _]
            | [192, 31, 196, _]
            | [192, 52, 193, _]
            | [192, 88, 99, _]
            | [192, 175, 48, _]
            | [198, 18 | 19, ..])
}

// RFC 8489 FINGERPRINT, if supplied, covers the message before that
// attribute with the header's final length. It is only a checksum.
fn fingerprint(prefix: &[u8]) -> u32 {
    let mut crc = !0u32;
    for byte in prefix {
        crc ^= u32::from(*byte);
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb8_8320 & (crc & 1).wrapping_neg());
        }
    }
    !crc ^ 0x5354_554e
}

// str0m's ICE parser requires MESSAGE-INTEGRITY. Plain Binding uses no
// credentials. Accept only IPv4 success replies for our exact transaction.
fn response(packet: &[u8], id: &[u8; 12]) -> Option<SocketAddrV4> {
    if !(HEADER..=MAX_REPLY).contains(&packet.len())
        || packet[..2] != [0x01, 0x01]
        || !packet.len().is_multiple_of(4)
        || usize::from(u16::from_be_bytes([packet[2], packet[3]])) != packet.len() - HEADER
        || packet[4..8] != COOKIE.to_be_bytes()
        || packet[8..HEADER] != *id
    {
        return None;
    }
    let mut xor = None;
    let mut plain = None;
    let mut pos = HEADER;
    while pos < packet.len() {
        let start = pos;
        let kind = u16::from_be_bytes(packet.get(pos..pos + 2)?.try_into().ok()?);
        let n = usize::from(u16::from_be_bytes(
            packet.get(pos + 2..pos + 4)?.try_into().ok()?,
        ));
        let value = packet.get(pos + 4..pos + 4 + n)?;
        pos += 4 + n.next_multiple_of(4);
        match kind {
            0x0020 | 0x0001 => {
                let [0, 1, hi, lo, a, b, c, d] = *value else {
                    return None;
                };
                let (slot, mask) = if kind == 0x0020 {
                    (&mut xor, COOKIE)
                } else {
                    (&mut plain, 0)
                };
                let ip = Ipv4Addr::from(u32::from_be_bytes([a, b, c, d]) ^ mask);
                let port = u16::from_be_bytes([hi, lo]) ^ (mask >> 16) as u16;
                let mapped = SocketAddrV4::new(ip, port);
                if !public(mapped) || slot.replace(mapped).is_some() {
                    return None;
                }
            }
            0x8028 => {
                if pos != packet.len() || value != fingerprint(&packet[..start]).to_be_bytes() {
                    return None;
                }
            }
            0x8000..=0xffff => {} // Ignore comprehension-optional attributes.
            _ => return None,
        }
    }
    if plain.is_some() && xor.is_some() && plain != xor {
        return None;
    }
    xor.or(plain)
}

fn binding() -> Option<([u8; 12], [u8; HEADER])> {
    let mut id = [0u8; 12];
    SystemRandom::new().fill(&mut id).ok()?;
    let mut request = [0u8; HEADER];
    request[1] = 1;
    request[4..8].copy_from_slice(&COOKIE.to_be_bytes());
    request[8..].copy_from_slice(&id);
    Some((id, request))
}

// str0m takes ownership of the ordinary UDP socket after address discovery.
// Keep it nonblocking and unregistered until then. In particular, never
// register a duplicate Windows socket with two different async drivers.
pub(super) async fn web_mapped(
    socket: &std::net::UdpSocket,
    server: SocketAddrV4,
) -> Option<SocketAddrV4> {
    let local = socket.local_addr().ok()?;
    #[cfg(not(test))]
    if !public(server) || local.ip().is_loopback() {
        return None;
    }
    #[cfg(test)]
    if !server.ip().is_loopback() || !local.ip().is_loopback() || server.port() == 0 {
        return None;
    }
    let (id, request) = binding()?;
    let server = SocketAddr::V4(server);
    let mut buf = [0u8; MAX_REPLY + 1];
    let start = Instant::now();
    for ms in [500, 900] {
        let until = start + Duration::from_millis(ms);
        if Instant::now() >= until {
            break;
        }
        socket.send_to(&request, server).ok()?;
        let mut wait = Duration::from_millis(4);
        for _ in 0..32 {
            if Instant::now() >= until {
                break;
            }
            match socket.recv_from(&mut buf) {
                Ok((n, from)) if from == server && n <= MAX_REPLY => {
                    if let Some(peer) = response(&buf[..n], &id) {
                        return Some(peer);
                    }
                }
                Ok(_) => {}
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                    tokio::time::sleep_until((Instant::now() + wait).min(until)).await;
                    wait = (wait * 2).min(Duration::from_millis(50));
                }
                Err(_) => return None,
            }
        }
    }
    None
}

pub(super) async fn mapped(
    socket: &dyn quinn::AsyncUdpSocket,
    server: SocketAddrV4,
) -> Option<SocketAddrV4> {
    #[cfg(not(test))]
    if !public(server) {
        return None;
    }
    #[cfg(test)]
    if !server.ip().is_loopback()
        || server.port() == 0
        || !socket.local_addr().ok()?.ip().is_loopback()
    {
        return None;
    }
    let start = Instant::now();
    let (id, request) = binding()?;
    let server = SocketAddr::V4(server);
    // A single retry uses the same transaction and the same local port.
    // Bound unrelated datagrams as well as elapsed time on this socket.
    for ms in [500, 900] {
        let deadline = start + Duration::from_millis(ms);
        if Instant::now() >= deadline {
            continue;
        }
        let exchange = async {
            super::socket::raw(socket, server, None, &request).ok()?;
            let mut buf = [0u8; MAX_REPLY + 1];
            for _ in 0..32 {
                let mut meta = [quinn::udp::RecvMeta::default()];
                let n = std::future::poll_fn(|cx| {
                    socket.poll_recv(cx, &mut [std::io::IoSliceMut::new(&mut buf)], &mut meta)
                })
                .await
                .ok()?;
                if n == 1
                    && meta[0].addr == server
                    && meta[0].len <= MAX_REPLY
                    && meta[0].len == meta[0].stride
                {
                    if let Some(peer) = response(&buf[..meta[0].len], &id) {
                        return Some(peer);
                    }
                }
            }
            None
        };
        if let Ok(result) = timeout_at(deadline, exchange).await {
            return result;
        }
    }
    None
}

// A Binding request has only a 20-byte header and a random transaction ID.
// No Allocate request, client identity, username, credential or media is sent.
// Resolve only this fixed service; a local override must be a numeric address.
#[cfg(not(test))]
pub(super) async fn server() -> Option<SocketAddrV4> {
    use std::net::ToSocketAddrs;
    if let Some(setting) = std::env::var_os("LUMA_STUN_SERVER") {
        return setting.to_str()?.parse().ok().filter(|s| public(*s));
    }
    // Bound the caller, including at shutdown when the OS resolver is slow.
    let (send, receive) = tokio::sync::oneshot::channel();
    std::thread::Builder::new()
        .name("luma-stun".into())
        .spawn(move || {
            let found = ("stun.cloudflare.com", 3478)
                .to_socket_addrs()
                .ok()
                .and_then(|mut ips| {
                    ips.find_map(|addr| match addr {
                        SocketAddr::V4(s) if public(s) => Some(s),
                        _ => None,
                    })
                });
            let _ = send.send(found);
        })
        .ok()?;
    tokio::time::timeout(Duration::from_millis(750), receive)
        .await
        .ok()?
        .ok()?
}

#[cfg(test)]
pub(super) async fn server() -> Option<SocketAddrV4> {
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::net::UdpSocket;
    use tokio::time::timeout;

    // Synthetic payload only. The test sockets send exclusively to loopback.
    const XOR: [u8; 12] = [0, 32, 0, 8, 0, 1, 0xf5, 0x23, 0x20, 0x10, 0xa7, 0x46];
    const PLAIN: [u8; 12] = [0, 1, 0, 8, 0, 1, 0xd4, 0x31, 1, 2, 3, 4];
    fn expected() -> SocketAddrV4 {
        SocketAddrV4::new(Ipv4Addr::new(1, 2, 3, 4), 54321)
    }
    fn packet(id: &[u8], attrs: &[u8]) -> Vec<u8> {
        let mut out = vec![1, 1];
        out.extend_from_slice(&(attrs.len() as u16).to_be_bytes());
        out.extend_from_slice(&[0x21, 0x12, 0xa4, 0x42]);
        out.extend_from_slice(id);
        out.extend_from_slice(attrs);
        out
    }
    #[test]
    fn addresses_are_limited_to_public_unicast_and_nonzero_ports() {
        assert!(public(expected()));
        assert!(!public(SocketAddrV4::new(*expected().ip(), 0)));
        for ip in [
            [0, 1, 2, 3],
            [10, 4, 5, 6],
            [100, 64, 0, 1],
            [100, 127, 255, 254],
            [127, 1, 1, 1],
            [169, 254, 1, 2],
            [172, 31, 1, 2],
            [192, 0, 0, 9],
            [192, 0, 2, 4],
            [192, 88, 99, 1],
            [192, 168, 1, 2],
            [198, 19, 0, 1],
            [198, 51, 100, 1],
            [203, 0, 113, 9],
            [224, 0, 0, 1],
            [240, 1, 1, 1],
            [255; 4],
        ] {
            assert!(!public(SocketAddrV4::new(ip.into(), 1)));
        }
    }
    #[test]
    fn validate_full_response_including_trailing_attributes() {
        let id = [42; 12];
        for attr in [XOR, PLAIN] {
            let good = packet(&id, &attr);
            assert!(response(&good, &id) == Some(expected()));
            for n in 0..good.len() {
                assert!(response(&good[..n], &id).is_none());
            }
            for i in [0, 1, 2, 3, 4, 8, 19, 20, 21, 22, 23, 24, 25] {
                let mut bad = good.clone();
                bad[i] ^= 1;
                assert!(response(&bad, &id).is_none());
            }
            assert!(response(&packet(&id, &attr.repeat(2)), &id).is_none());
        }
        let mut attrs = XOR.to_vec();
        attrs.extend_from_slice(&PLAIN);
        assert!(response(&packet(&id, &attrs), &id) == Some(expected()));
        attrs[23] ^= 1;
        assert!(response(&packet(&id, &attrs), &id).is_none());
        for tail in [
            [0x80, 1, 0, 1],
            [0x80, 1, 0xff, 0xff],
            [0x80, 0x28, 0, 0],
            [0x00, 9, 0, 0],
        ] {
            let mut attrs = XOR.to_vec();
            attrs.extend_from_slice(&tail);
            assert!(response(&packet(&id, &attrs), &id).is_none());
        }
        let mut attrs = PLAIN;
        attrs[6..8].fill(0);
        assert!(response(&packet(&id, &attrs), &id).is_none());
        let mut attrs = XOR;
        attrs[8] = 127 ^ 0x21;
        assert!(response(&packet(&id, &attrs), &id).is_none());
        assert!(response(&packet(&id, &vec![0; MAX_REPLY]), &id).is_none());
    }
    #[test]
    fn software_padding_and_optional_final_fingerprint() {
        let id = [21; 12];
        assert_eq!(fingerprint(b"123456789"), 0xcbf4_3926 ^ 0x5354_554e);
        let mut attrs = vec![0x80, 0x22, 0, 3, b'a', b'b', b'c', 0];
        attrs.extend_from_slice(&XOR);
        attrs.extend_from_slice(&[0x80, 0x28, 0, 4, 0, 0, 0, 0]);
        let mut data = packet(&id, &attrs);
        let end = data.len() - 8;
        let sum = fingerprint(&data[..end]).to_be_bytes();
        data[end + 4..].copy_from_slice(&sum);
        assert!(response(&data, &id) == Some(expected()));
        data[end + 4] ^= 1;
        assert!(response(&data, &id).is_none());
    }

    async fn local() -> (UdpSocket, SocketAddrV4) {
        let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
        let SocketAddr::V4(addr) = socket.local_addr().unwrap() else {
            unreachable!()
        };
        (socket, addr)
    }
    #[tokio::test]
    async fn binding_uses_original_socket_and_checks_sender_and_transaction() {
        let client = super::super::tests::port().await;
        let SocketAddr::V4(expected_from) = client.local_addr().unwrap() else {
            unreachable!()
        };
        let (server, address) = local().await;
        let (other, _) = local().await;
        let simulate = async {
            let mut buf = [0; 64];
            let (n, from) = server.recv_from(&mut buf).await.unwrap();
            assert!(from == SocketAddr::V4(expected_from));
            assert_eq!(n, HEADER);
            assert!(buf[..8] == [0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42]);
            let mut wrong = packet(&buf[8..n], &XOR);
            wrong[27] ^= 1;
            other.send_to(&wrong, from).await.unwrap();
            wrong[8] ^= 1;
            server.send_to(&wrong, from).await.unwrap();
            server
                .send_to(&packet(&buf[8..n], &XOR), from)
                .await
                .unwrap();
        };
        let (result, ()) = timeout(Duration::from_secs(2), async {
            tokio::join!(mapped(client.as_ref(), address), simulate)
        })
        .await
        .unwrap();
        assert!(result == Some(expected()));
    }
    #[tokio::test]
    async fn web_binding_uses_original_socket_and_checks_sender_and_transaction() {
        let client = std::net::UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        client.set_nonblocking(true).unwrap();
        let SocketAddr::V4(expected_from) = client.local_addr().unwrap() else {
            unreachable!()
        };
        let (server, address) = local().await;
        let (other, _) = local().await;
        let simulate = async {
            let mut buf = [0; 64];
            let (n, from) = server.recv_from(&mut buf).await.unwrap();
            assert!(from == SocketAddr::V4(expected_from));
            assert_eq!(n, HEADER);
            assert!(buf[..8] == [0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42]);
            let mut wrong = packet(&buf[8..n], &XOR);
            wrong[27] ^= 1;
            other.send_to(&wrong, from).await.unwrap();
            wrong[8] ^= 1;
            server.send_to(&wrong, from).await.unwrap();
            server
                .send_to(&packet(&buf[8..n], &XOR), from)
                .await
                .unwrap();
        };
        let (result, ()) = timeout(Duration::from_secs(2), async {
            tokio::join!(web_mapped(&client, address), simulate)
        })
        .await
        .unwrap();
        assert!(result == Some(expected()));
    }
    #[tokio::test]
    async fn silent_server_is_bounded_and_retry_reuses_transaction() {
        let client = super::super::tests::port().await;
        let (server, address) = local().await;
        let result = timeout(Duration::from_secs(2), mapped(client.as_ref(), address))
            .await
            .unwrap();
        assert!(result.is_none());
        let mut first = [0; HEADER];
        let mut second = [0; HEADER];
        let (n, a) = server.try_recv_from(&mut first).unwrap();
        let (m, b) = server.try_recv_from(&mut second).unwrap();
        assert!(a == b && n == HEADER && m == HEADER && first == second);
        assert!(server.try_recv_from(&mut second).is_err());
    }
}
