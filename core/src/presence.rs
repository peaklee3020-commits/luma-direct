//! Presence is only a hint that a previously paired host is waiting.
//! The listener owns rate limiting. This module never enumerates a network,
//! establishes a session, or issues/replaces a device credential.
use crate::access::Vault;
use ring::{
    hmac,
    rand::{SecureRandom, SystemRandom},
};
use std::{
    net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, UdpSocket},
    time::{Duration, Instant},
};
use zeroize::Zeroizing;

const PORT: u16 = 49328;
const LIMIT: usize = 16;
const PERIOD: Duration = Duration::from_secs(3);
const TTL: Duration = Duration::from_secs(7);
const QUERY: &[u8; 8] = b"LUMA4PR?";
const REPLY: &[u8; 8] = b"LUMA4PR!";
const BODY: usize = 40;
pub const PACKET_LEN: usize = BODY + 32;

// Each direction authenticates a distinct prefix, the client's one-time
// challenge and 16 fresh random bytes. Neither record carries a device ID.
fn packet(key: &[u8], echo: Option<&[u8; 16]>) -> Option<[u8; PACKET_LEN]> {
    let mut data = [0; PACKET_LEN];
    let random = if let Some(nonce) = echo {
        data[..8].copy_from_slice(REPLY);
        data[8..24].copy_from_slice(nonce);
        &mut data[24..BODY]
    } else {
        data[..8].copy_from_slice(QUERY);
        &mut data[8..BODY]
    };
    SystemRandom::new().fill(random).ok()?;
    let tag = hmac::sign(&hmac::Key::new(hmac::HMAC_SHA256, key), &data[..BODY]);
    data[BODY..].copy_from_slice(tag.as_ref());
    Some(data)
}

fn authentic(key: &[u8], data: &[u8]) -> bool {
    data.len() == PACKET_LEN
        && hmac::verify(
            &hmac::Key::new(hmac::HMAC_SHA256, key),
            &data[..BODY],
            &data[BODY..],
        )
        .is_ok()
}

#[cfg(test)]
pub(crate) fn fixture_query(device: &crate::access::Device) -> [u8; PACKET_LEN] {
    packet(device.key.as_ref(), None).unwrap()
}

pub fn answer(v: &Vault, data: &[u8]) -> Option<Vec<u8>> {
    if !v.enabled() || data.len() != PACKET_LEN || !data.starts_with(QUERY) {
        return None;
    }
    let peer = v
        .devices
        .iter()
        .filter(|d| d.inbound)
        .take(LIMIT)
        .find(|d| authentic(d.key.as_ref(), data))?;
    Some(packet(peer.key.as_ref(), Some(data[8..24].try_into().ok()?))?.to_vec())
}

struct Peer {
    bit: u32,
    target: SocketAddr,
    key: Zeroizing<[u8; 32]>,
    challenge: Option<[u8; 16]>,
    seen: Option<Instant>,
}

pub struct Presence {
    peers: Vec<Peer>,
    sockets: [Option<UdpSocket>; 2],
    queried: Option<Instant>,
}

fn socket(v6: bool) -> Option<UdpSocket> {
    let ip = if v6 {
        IpAddr::V6(Ipv6Addr::UNSPECIFIED)
    } else {
        IpAddr::V4(Ipv4Addr::UNSPECIFIED)
    };
    let sock = UdpSocket::bind((ip, 0)).ok()?;
    sock.set_nonblocking(true).ok()?;
    Some(sock)
}

impl Presence {
    fn new(v: &Vault) -> Self {
        // Preserve exactly the newest-first order of Vault::trusted_endpoint.
        // Only copy outbound device secrets, never the whole credential store.
        let peers = v
            .devices
            .iter()
            .rev()
            .filter(|d| !d.inbound)
            .take(LIMIT)
            .enumerate()
            .filter_map(|(index, d)| {
                let mut target = d.peer;
                let ip = target.ip().to_canonical();
                if ip.is_unspecified() || ip.is_multicast() || ip == IpAddr::V4(Ipv4Addr::BROADCAST)
                {
                    return None;
                }
                target.set_ip(ip);
                target.set_port(PORT);
                Some(Peer {
                    bit: 1 << index,
                    target,
                    key: d.key.clone(),
                    challenge: None,
                    seen: None,
                })
            })
            .collect();
        Self {
            peers,
            sockets: [None, None],
            queried: None,
        }
    }

    fn query(&mut self, now: Instant) {
        self.queried = Some(now);
        for peer in &mut self.peers {
            // A missed query still invalidates the old challenge. A delayed
            // reply cannot mark a sleeping client online after wake.
            peer.challenge = None;
            let v6 = peer.target.is_ipv6();
            let slot = &mut self.sockets[v6 as usize];
            if slot.is_none() {
                *slot = socket(v6);
            }
            let Some(sock) = slot else { continue };
            let Some(bytes) = packet(peer.key.as_ref(), None) else {
                continue;
            };
            if matches!(sock.send_to(&bytes, peer.target), Ok(PACKET_LEN)) {
                peer.challenge = bytes[8..24].try_into().ok();
            }
        }
    }

    fn poll(&mut self, now: Instant) -> u32 {
        if self
            .queried
            .is_none_or(|t| now.saturating_duration_since(t) >= PERIOD)
        {
            self.query(now);
        }
        for sock in self.sockets.iter().flatten() {
            Self::receive(&mut self.peers, now, |buf| sock.recv_from(buf));
        }
        self.peers
            .iter()
            .filter(|p| {
                p.seen
                    .is_some_and(|t| now.saturating_duration_since(t) < TTL)
            })
            .fold(0, |bits, p| bits | p.bit)
    }

    fn receive(
        peers: &mut [Peer],
        now: Instant,
        mut recv: impl FnMut(&mut [u8]) -> std::io::Result<(usize, SocketAddr)>,
    ) {
        use std::io::ErrorKind;
        // Bounded, nonblocking work on the UI timer. Oversized datagrams
        // cannot become valid by truncation.
        let mut buf = [0; PACKET_LEN + 1];
        for _ in 0..64 {
            let (n, from) = match recv(&mut buf) {
                Ok(packet) => packet,
                // The shared UDP socket can surface an earlier destination's
                // reachability error before a different host's valid reply.
                Err(e)
                    if matches!(
                        e.kind(),
                        ErrorKind::ConnectionReset
                            | ErrorKind::ConnectionRefused
                            | ErrorKind::Interrupted
                    ) =>
                {
                    continue
                }
                Err(_) => break,
            };
            if n != PACKET_LEN || !buf.starts_with(REPLY) {
                continue;
            }
            for peer in peers.iter_mut() {
                if peer.target == from
                    && peer.challenge.as_ref().is_some_and(|c| c == &buf[8..24])
                    && authentic(peer.key.as_ref(), &buf[..n])
                {
                    peer.challenge = None;
                    peer.seen = Some(now);
                    break;
                }
            }
        }
    }
}

// The UI owns this snapshot. Reopen it when the saved device list changes.
#[no_mangle]
pub unsafe extern "C" fn ld_presence_open(v: *const Vault) -> *mut Presence {
    let Some(v) = v.as_ref() else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Presence::new(v)))
}
#[no_mangle]
pub unsafe extern "C" fn ld_presence_poll(p: *mut Presence) -> u32 {
    p.as_mut().map_or(0, |state| state.poll(Instant::now()))
}
#[no_mangle]
pub unsafe extern "C" fn ld_presence_close(p: *mut Presence) {
    if !p.is_null() {
        drop(Box::from_raw(p));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::access::Device;

    fn pair() -> (Vault, Vault) {
        let mut host = Vault::default();
        host.configure_personal("test-only personal fixture")
            .unwrap();
        let mut viewer = Vault::default();
        let mut d = Device::new("127.0.0.1:49327".parse().unwrap(), 1).unwrap();
        host.add(d.clone()).unwrap();
        d.inbound = false;
        viewer.add(d).unwrap();
        (host, viewer)
    }

    #[test]
    fn only_active_inbound_trust_can_answer_an_authenticated_query() {
        let (mut host, viewer) = pair();
        let key = viewer.devices[0].key.as_ref();
        let request = packet(key, None).unwrap();
        let response = answer(&host, &request).expect("authorized peer is waiting");
        assert_eq!(response.len(), request.len());
        assert_ne!(request.as_slice(), response);
        assert!(answer(&viewer, &request).is_none());
        assert!(answer(&host, &response).is_none());
        assert!(answer(&host, &request[..request.len() - 1]).is_none());
        let mut modified = request;
        modified[12] ^= 1;
        assert!(answer(&host, &modified).is_none());
        host.devices.clear();
        assert!(answer(&host, &request).is_none());
    }

    fn fixture() -> (Vault, Presence, UdpSocket) {
        let (host, mut viewer) = pair();
        let mut other = Device::new("127.0.0.1:49999".parse().unwrap(), 2).unwrap();
        other.inbound = false;
        viewer.add(other).unwrap();
        viewer.devices.push(host.devices[0].clone());
        assert_eq!(
            viewer.trusted_endpoint(0).as_deref(),
            Some("127.0.0.1:49999")
        );
        assert_eq!(viewer.trusted_endpoint(1).as_deref(), Some("127.0.0.1"));
        let mut p = Presence::new(&viewer);
        assert_eq!(p.peers.len(), 2);
        let listener = UdpSocket::bind(("127.0.0.1", 0)).unwrap();
        listener
            .set_read_timeout(Some(Duration::from_millis(250)))
            .unwrap();
        for peer in &mut p.peers {
            assert_eq!(peer.target, "127.0.0.1:49328".parse().unwrap());
            // Never send a fixture to an actual installation or a fixed port.
            peer.target = listener.local_addr().unwrap();
        }
        (host, p, listener)
    }

    fn receive(host: &Vault, sock: &UdpSocket) -> (Vec<u8>, SocketAddr) {
        let mut result = None;
        for _ in 0..2 {
            let mut buf = [0; PACKET_LEN + 1];
            let (n, addr) = sock
                .recv_from(&mut buf)
                .expect("expected local presence query");
            assert_eq!(n, 72);
            if let Some(response) = answer(host, &buf[..n]) {
                assert!(result.is_none());
                result = Some((response, addr));
            }
        }
        result.expect("trusted endpoint was omitted")
    }

    #[test]
    fn local_poll_reports_saved_order_once_then_expires_despite_duplicate_replies() {
        let (host, mut p, sock) = fixture();
        let start = Instant::now();
        let tick = |p: &mut Presence, ms| p.poll(start + Duration::from_millis(ms));
        assert_eq!(tick(&mut p, 0), 0);
        let (reply, addr) = receive(&host, &sock);
        let deliver = |p: &Presence, sender: &UdpSocket, data: &[u8]| {
            sender.send_to(data, addr).unwrap();
            let client = p.sockets[0].as_ref().unwrap();
            let deadline = Instant::now() + Duration::from_millis(500);
            // Wait for loopback delivery, without consuming the packet or
            // advancing the simulated UI clock.
            loop {
                match client.peek_from(&mut [0; PACKET_LEN + 1]) {
                    Ok(_) => break,
                    Err(e)
                        if e.kind() == std::io::ErrorKind::WouldBlock
                            && Instant::now() < deadline =>
                    {
                        std::thread::sleep(Duration::from_millis(1))
                    }
                    Err(e) => panic!("loopback response unavailable: {e}"),
                }
            }
        };
        let other = UdpSocket::bind(("127.0.0.1", 0)).unwrap();
        deliver(&p, &other, &reply);
        assert_eq!(tick(&mut p, 50), 0, "unexpected sender marked online");
        let mut shortened = reply.clone();
        shortened.pop();
        deliver(&p, &sock, &shortened);
        assert_eq!(tick(&mut p, 60), 0);
        let mut modified = reply.clone();
        modified[PACKET_LEN - 1] ^= 1;
        deliver(&p, &sock, &modified);
        assert_eq!(tick(&mut p, 70), 0);
        deliver(&p, &sock, &reply);
        assert_eq!(tick(&mut p, 100), 2);
        deliver(&p, &sock, &reply);
        assert_eq!(tick(&mut p, 2100), 2);
        assert_eq!(tick(&mut p, 3200), 2);
        let (next, _) = receive(&host, &sock);
        assert_ne!(next, reply);
        deliver(&p, &sock, &reply);
        assert_eq!(tick(&mut p, 3600), 2);
        assert_eq!(tick(&mut p, 7300), 0, "stale answer extended presence");
        deliver(&p, &sock, &next);
        assert_eq!(tick(&mut p, 7400), 0, "late answer revived presence");
    }

    #[test]
    fn ffi_ipv6_presence_matches_the_oldest_saved_device_at_the_limit() {
        let listener = UdpSocket::bind((Ipv6Addr::LOCALHOST, 0)).unwrap();
        listener
            .set_read_timeout(Some(Duration::from_millis(500)))
            .unwrap();
        let mut viewer = Vault::default();
        let mut host = Vault::default();
        host.configure_personal("test-only personal fixture")
            .unwrap();
        for index in 0..16 {
            let address = SocketAddr::new(Ipv6Addr::LOCALHOST.into(), 49000 + index);
            let mut device = Device::new(address, 2).unwrap();
            if matches!(index, 0 | 14) {
                host.add(device.clone()).unwrap();
            }
            device.inbound = false;
            viewer.add(device).unwrap();
        }
        let p = unsafe { ld_presence_open(&viewer) };
        assert!(!p.is_null());
        {
            let state = unsafe { &mut *p };
            assert_eq!(state.peers.len(), 16);
            for peer in &mut state.peers {
                assert_eq!(
                    peer.target,
                    SocketAddr::new(Ipv6Addr::LOCALHOST.into(), 49328)
                );
                peer.target = listener.local_addr().unwrap();
            }
        }
        assert_eq!(unsafe { ld_presence_poll(p) }, 0);
        for _ in 0..16 {
            let mut buffer = [0; PACKET_LEN + 1];
            let (n, src) = listener.recv_from(&mut buffer).unwrap();
            if let Some(bytes) = answer(&host, &buffer[..n]) {
                listener.send_to(&bytes, src).unwrap();
            }
        }
        let end = Instant::now() + Duration::from_millis(500);
        let mut bits = unsafe { ld_presence_poll(p) };
        while bits != 0x8002 && Instant::now() < end {
            std::thread::sleep(Duration::from_millis(1));
            bits = unsafe { ld_presence_poll(p) };
        }
        unsafe { ld_presence_close(p) };
        assert_eq!(bits, 0x8002);
        listener.set_nonblocking(true).unwrap();
        assert_eq!(
            listener
                .recv_from(&mut [0; PACKET_LEN + 1])
                .unwrap_err()
                .kind(),
            std::io::ErrorKind::WouldBlock
        );
    }

    #[test]
    fn an_unreachable_saved_host_does_not_mask_a_different_hosts_reply() {
        use std::io::ErrorKind;
        let (host, mut p, _) = fixture();
        let request = packet(p.peers[1].key.as_ref(), None).unwrap();
        p.peers[1].challenge = Some(request[8..24].try_into().unwrap());
        let reply = answer(&host, &request).unwrap();
        let from = p.peers[1].target;
        let now = Instant::now();
        let mut step = 0;
        Presence::receive(&mut p.peers, now, |buf| {
            step += 1;
            match step {
                1 => Err(ErrorKind::ConnectionReset.into()),
                2 => Err(ErrorKind::ConnectionRefused.into()),
                3 => {
                    buf[..reply.len()].copy_from_slice(&reply);
                    Ok((reply.len(), from))
                }
                _ => Err(ErrorKind::WouldBlock.into()),
            }
        });
        assert!(p.peers[0].seen.is_none());
        assert_eq!(p.peers[1].seen, Some(now));
    }

    #[test]
    fn no_outbound_authorization_means_no_queries() {
        let (host, _) = pair();
        unsafe {
            assert!(ld_presence_open(std::ptr::null()).is_null());
            assert_eq!(ld_presence_poll(std::ptr::null_mut()), 0);
            ld_presence_close(std::ptr::null_mut());
            let p = ld_presence_open(&host);
            assert!(!p.is_null());
            assert_eq!(ld_presence_poll(p), 0);
            assert!((*p).peers.is_empty());
            ld_presence_close(p);
        }
    }
}
