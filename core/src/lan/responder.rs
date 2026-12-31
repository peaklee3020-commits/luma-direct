//! The waiting app answers discovery questions. The caller drops this
//! object as soon as there is a session, a prompt, or sharing is stopped.
use super::*;
use crate::{access::Vault, presence};
use std::{
    ffi::{c_char, CStr},
    net::{IpAddr, Ipv6Addr},
};

pub(super) const QUERY: &[u8; 16] = b"LUMA4WHO\0\0\0\0\0\0\0\0";

pub struct Responder {
    visible: bool,
    bind: Option<IpAddr>,
    only: Option<IpAddr>,
    port: u16,
    shared: Option<Arc<Shared>>,
    sockets: Vec<UdpSocket>,
    nets: Vec<Lan>,
    window: Instant,
    answered: u32,
    heartbeats: heartbeat::Replies,
}
impl Responder {
    #[cfg(test)]
    fn test(bind: Option<IpAddr>, nets: Vec<Lan>) -> Self {
        Self {
            visible: true,
            bind,
            only: None,
            port: PORT,
            shared: None,
            sockets: vec![],
            nets,
            window: Instant::now(),
            answered: 0,
            heartbeats: heartbeat::Replies::fixture(),
        }
    }
    fn matching(&self, n: &Lan) -> bool {
        self.bind.is_none_or(|ip| ip == IpAddr::V4(n.ip))
    }
    fn allowed(&self, ip: IpAddr) -> bool {
        self.only.is_none_or(|target| target == ip)
    }
    fn public_target(&self, from: SocketAddr, data: &[u8]) -> Option<SocketAddr> {
        if !self.visible || self.only.is_some() || data != QUERY {
            return None;
        }
        let IpAddr::V4(ip) = from.ip() else {
            return None;
        };
        if self.nets.iter().any(|n| n.ip == ip) {
            return None;
        }
        self.nets
            .iter()
            .any(|n| self.matching(n) && n.accepts(ip))
            .then(|| SocketAddr::new(ip.into(), self.port))
    }
    fn refresh(&mut self, b: &[u8; 16]) -> bool {
        if !self.visible || self.only.is_some() {
            return false;
        }
        let current: Vec<_> = links().into_iter().filter(|n| self.matching(n)).collect();
        for sock in self
            .sockets
            .iter()
            .chain(self.shared.iter().map(|s| &s.udp))
        {
            for net in &current {
                if !self.nets.iter().any(|n| n.ip == net.ip) {
                    let _ = sock.join_multicast_v4(&GROUP, &net.ip);
                }
            }
        }
        self.nets = current;
        let mut sent = false;
        for network in &self.nets {
            sent |= announce(*network, b).unwrap_or(false);
        }
        sent
    }
    fn poll(&mut self, vault: Option<&Vault>, b: &[u8; 16]) {
        if self.window.elapsed() >= Duration::from_secs(1) {
            self.window = Instant::now();
            self.answered = 0;
        }
        // An IP-restricted responder may use wildcard broadcast discovery
        // but must receive directed queries on its own exact socket.
        let picker = self
            .bind
            .filter(IpAddr::is_ipv4)
            .and_then(|_| Shared::existing());
        self.poll_sockets(vault, b, picker.as_ref());
    }

    fn poll_sockets(&mut self, vault: Option<&Vault>, b: &[u8; 16], picker: Option<&Arc<Shared>>) {
        let mut heartbeats = std::mem::take(&mut self.heartbeats);
        let mut count = self.answered;
        let mut answer = |sock: &UdpSocket, from: SocketAddr, bytes: &[u8], direct: bool| {
            if count >= 48 || !self.allowed(from.ip()) {
                return;
            }
            if let Some(target) = self.public_target(from, bytes) {
                count += 1;
                let _ = sock.send_to(b, target);
            } else if direct && bytes.len() == presence::PACKET_LEN {
                if let Some(reply) = vault.and_then(|v| presence::answer(v, bytes)) {
                    count += 1;
                    let _ = sock.send_to(&reply, from);
                }
            } else if direct && self.visible {
                if let Some(reply) = heartbeats.answer(from, bytes, b, Instant::now()) {
                    count += 1;
                    let _ = sock.send_to(&reply, from);
                }
            }
        };
        if let Some(shared) = self.shared.as_ref().or(picker) {
            let response = self
                .shared
                .as_ref()
                .map(|s| &s.udp)
                .or_else(|| self.sockets.first());
            if let Some(sock) = response {
                for (from, data, arrived) in shared.questions() {
                    if arrived.elapsed() < Duration::from_secs(1) {
                        answer(
                            sock,
                            from,
                            &data,
                            self.bind.is_none() && self.shared.is_some(),
                        );
                    }
                }
            }
        }
        let mut bytes = [0u8; presence::PACKET_LEN + 1];
        for sock in &self.sockets {
            if self
                .bind
                .is_some_and(|ip| !sock.local_addr().is_ok_and(|addr| addr.ip() == ip))
            {
                continue;
            }
            // Bound work on the UI tick even in a noisy multicast domain.
            for _ in 0..16 {
                let Ok((n, from)) = sock.recv_from(&mut bytes) else {
                    break;
                };
                if let Some(picker) = &picker {
                    picker.forward_advert(from, &bytes[..n]);
                }
                answer(sock, from, &bytes[..n], true);
            }
        }
        self.answered = count;
        self.heartbeats = heartbeats;
    }
}
unsafe fn open(local: *const c_char, peer: *const c_char, visible: u32) -> Option<Responder> {
    if local.is_null() || peer.is_null() {
        return None;
    }
    let local = CStr::from_ptr(local).to_str().ok()?;
    let target = CStr::from_ptr(peer).to_str().ok()?;
    let bind = if local.is_empty() {
        None
    } else {
        let ip: IpAddr = local.parse().ok()?;
        if ip.is_unspecified() || ip.is_multicast() || ip == IpAddr::V4(Ipv4Addr::BROADCAST) {
            return None;
        }
        Some(ip)
    };
    let only = if target.is_empty() {
        None
    } else {
        Some(crate::net::parse(target).ok()?.ip())
    };
    let mut sockets = Vec::new();
    let mut shared = None;
    if let Some(ip) = bind {
        sockets.extend(shared::socket(SocketAddr::new(ip, PORT)))
    } else {
        shared = Shared::open().ok();
        sockets.extend(shared::socket(SocketAddr::from((
            Ipv6Addr::UNSPECIFIED,
            PORT,
        ))));
    }
    Some(Responder {
        visible: visible != 0,
        bind,
        only,
        port: PORT,
        shared,
        sockets,
        nets: Vec::new(),
        window: Instant::now(),
        answered: 0,
        heartbeats: heartbeat::Replies::default(),
    })
}
#[no_mangle]
pub unsafe extern "C" fn ld_responder_open(
    local: *const c_char,
    peer: *const c_char,
    visible: u32,
) -> *mut Responder {
    open(local, peer, visible)
        .map(|r| Box::into_raw(Box::new(r)))
        .unwrap_or_default()
}
#[no_mangle]
pub unsafe extern "C" fn ld_responder_poll(
    r: *mut Responder,
    vault: *const Vault,
    os: u32,
    alias: u32,
    flags: u32,
    publish: u32,
) -> u32 {
    let (Some(r), Some(b)) = (r.as_mut(), beacon(os, alias, flags)) else {
        return 0;
    };
    let sent = publish != 0 && r.refresh(&b);
    r.poll(vault.as_ref(), &b);
    u32::from(sent)
}
#[no_mangle]
pub unsafe extern "C" fn ld_responder_close(r: *mut Responder) {
    if !r.is_null() {
        drop(Box::from_raw(r));
    }
}
#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_visible_waiting_hosts_answer_on_the_selected_socket_and_allowed_peer() {
        use heartbeat::{ld_heartbeat_poll, Heartbeat, HeartbeatEntry};
        let local = IpAddr::V4(Ipv4Addr::LOCALHOST);
        let other = IpAddr::from([10, 100, 0, 33]);
        let signal = beacon(2, 1345, TCP_ONLY | VIEW_ONLY).unwrap();
        // Bind a second loopback port to stand in for the wildcard picker.
        // A pinned responder may not answer a unicast question received there.
        for (visible, bind, only, use_picker, expect) in [
            (true, None, None, true, true),
            (true, Some(local), None, false, true),
            (true, Some(local), Some(local), false, true),
            (false, Some(local), None, false, false),
            (false, None, None, true, false),
            (true, Some(local), Some(other), false, false),
            (true, Some(local), Some(local), true, false),
            (true, Some(other), None, false, false),
        ] {
            let mut host = Responder::test(bind, vec![]);
            host.visible = visible;
            host.only = only;
            let picker = Arc::new(Shared::new(heartbeat::socket(local).unwrap()));
            let dedicated = heartbeat::socket(local).unwrap();
            let target = if use_picker { &picker.udp } else { &dedicated };
            let mut viewer = Heartbeat::loopback(target.local_addr().unwrap());
            if bind.is_none() {
                host.shared = Some(picker.clone());
            } else {
                host.sockets.push(dedicated);
            }
            let mut row = HeartbeatEntry {
                ip: [0; 64],
                state: 0,
                platform: 0,
                flags: 0,
            };
            row.ip[..9].copy_from_slice(b"127.0.0.1");
            unsafe { ld_heartbeat_poll(&mut viewer, &mut row, 1) };
            assert_eq!((row.state, row.platform, row.flags), (1, 0, 0));
            for _ in 0..30 {
                assert!(picker.adverts().is_empty());
                host.poll_sockets(None, &signal, Some(&picker));
                unsafe { ld_heartbeat_poll(&mut viewer, &mut row, 1) };
                if row.state == 2 {
                    break;
                }
                std::thread::sleep(Duration::from_millis(2));
            }
            assert_eq!(host.answered, u32::from(expect));
            assert_eq!(
                (row.state, row.platform, row.flags),
                if expect { (2, 2, MASK) } else { (1, 0, 0) }
            );
        }
    }

    #[test]
    fn picker_and_responder_share_one_socket_without_stealing_questions_or_announcements() {
        let mut vault = Vault::default();
        vault.configure_personal("synthetic access only").unwrap();
        let local = SocketAddr::from((Ipv4Addr::LOCALHOST, 0));
        let peer = UdpSocket::bind(local).unwrap();
        let address = peer.local_addr().unwrap();
        peer.set_read_timeout(Some(Duration::from_secs(1))).unwrap();
        let device = crate::access::Device::new(address, 2).unwrap();
        let challenge = presence::fixture_query(&device);
        vault.add(device).unwrap();
        let expected = beacon(1, 1881, VIEW_ONLY).unwrap();
        let remote = beacon(2, 1441, 0).unwrap();
        for picker_first in [false, true] {
            let registry = std::sync::Mutex::default();
            let one = Shared::acquire(&registry, local).unwrap();
            let two = Shared::acquire(&registry, local).unwrap();
            assert!(Arc::ptr_eq(&one, &two));
            let addr = one.udp.local_addr().unwrap();
            let net = Lan {
                ip: Ipv4Addr::new(127, 0, 0, 2),
                mask: 0xffffff00,
            };
            let mut picker = Browser {
                socket: one,
                nets: vec![net],
                entries: Vec::new(),
                renew: None,
            };
            let mut host = Responder::test(None, vec![net]);
            host.port = address.port();
            host.shared = Some(two);
            for packet in [QUERY.as_slice(), &challenge, &remote] {
                peer.send_to(packet, addr).unwrap();
            }
            for _ in 0..100 {
                if picker_first {
                    picker.read(Instant::now());
                }
                host.poll(Some(&vault), &expected);
                if !picker_first {
                    picker.read(Instant::now());
                }
                if host.answered == 2 && !picker.entries.is_empty() {
                    break;
                }
                std::thread::sleep(Duration::from_millis(2));
            }
            assert_eq!(host.answered, 2);
            assert_eq!(picker.entries[0].0.alias, 1441);
            let mut data = [0; presence::PACKET_LEN + 1];
            let mut replies = (false, false);
            for _ in 0..2 {
                let (len, source) = peer.recv_from(&mut data).unwrap();
                assert_eq!(source, addr);
                if data[..len] == expected {
                    replies.0 = true;
                } else {
                    assert_eq!(len, presence::PACKET_LEN);
                    assert_eq!(&data[8..24], &challenge[8..24]);
                    replies.1 = true;
                }
            }
            assert_eq!(replies, (true, true));
            drop(picker);
            assert!(registry.lock().unwrap().upgrade().is_some());
            drop(host);
            assert!(registry.lock().unwrap().upgrade().is_none());
        }
    }

    #[test]
    fn answer_only_on_the_chosen_network_and_only_while_visible() {
        let here = Lan {
            ip: Ipv4Addr::new(192, 168, 5, 10),
            mask: 0xffffff00,
        };
        let there = Lan {
            ip: Ipv4Addr::new(10, 2, 3, 5),
            mask: 0xffffff00,
        };
        let mut r = Responder::test(Some(here.ip.into()), vec![here, there]);
        let peer = SocketAddr::from(([192, 168, 5, 19], 52380));
        let other = SocketAddr::from(([10, 2, 3, 19], 52380));
        let msg = beacon(2, 1854, VIEW_ONLY).unwrap();
        assert!(r.public_target(other, QUERY).is_none());
        assert!(r.public_target(peer, &msg).is_none());
        assert!(r.public_target(peer, b"LUMA4WHO").is_none());
        assert_eq!(
            r.public_target(peer, QUERY).unwrap(),
            SocketAddr::from(([192, 168, 5, 19], PORT))
        );
        r.visible = false;
        assert!(r.public_target(peer, QUERY).is_none());
        r.visible = true;
        r.only = Some(other.ip());
        assert!(!r.allowed(peer.ip()));
        assert!(r.public_target(peer, QUERY).is_none());
    }
    #[test]
    fn loopback_question_returns_a_compatible_beacon_and_never_echoes_to_arbitrary_ports() {
        let host = UdpSocket::bind(("127.0.0.1", 0)).unwrap();
        let viewer = UdpSocket::bind(("127.0.0.1", 0)).unwrap();
        host.set_nonblocking(true).unwrap();
        viewer
            .set_read_timeout(Some(Duration::from_secs(1)))
            .unwrap();
        let mut r = Responder::test(
            None,
            vec![Lan {
                ip: Ipv4Addr::new(127, 0, 0, 2),
                mask: 0xffffff00,
            }],
        );
        viewer.send_to(QUERY, host.local_addr().unwrap()).unwrap();
        let mut data = [0; 32];
        r.sockets.push(host);
        r.port = viewer.local_addr().unwrap().port();
        let b = beacon(1, 9998, TCP_ONLY).unwrap();
        for _ in 0..20 {
            r.poll(None, &b);
            if r.answered > 0 {
                break;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        let (n, _) = viewer.recv_from(&mut data).unwrap();
        assert_eq!(&data[..n], &b);
    }
}

#[cfg(test)]
#[path = "paired.rs"]
mod paired;
