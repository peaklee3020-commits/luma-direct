//! Local discovery while visible. Only a waiting desktop advertises, and a browser
//! only listens while the device picker is open. A beacon is an address hint,
//! never an identity, credential, approval or instruction to connect.
mod heartbeat;
mod responder;
mod shared;
use crate::protocol::{TCP_ONLY, VIEW_ONLY};
use if_addrs::IfAddr;
use shared::Shared;
use socket2::SockRef;
use std::{
    io,
    net::{Ipv4Addr, SocketAddr, UdpSocket},
    ptr,
    sync::Arc,
    time::{Duration, Instant},
};

const PORT: u16 = 49328;
const GROUP: Ipv4Addr = Ipv4Addr::new(239, 255, 49, 127);
const MAGIC: &[u8; 8] = b"LUMA3LAN";
const TTL: Duration = Duration::from_secs(4);
const MAX_PEERS: usize = 48;
const MASK: u32 = TCP_ONLY | VIEW_ONLY;

#[derive(Clone, Copy)]
struct Lan {
    ip: Ipv4Addr,
    mask: u32,
}
impl Lan {
    fn broadcast(self) -> Ipv4Addr {
        (u32::from(self.ip) | !self.mask).into()
    }
    fn accepts(self, addr: Ipv4Addr) -> bool {
        let source = u32::from(addr);
        addr != self.ip
            && (source & self.mask) == (u32::from(self.ip) & self.mask)
            && (source & !self.mask) != 0
            && addr != self.broadcast()
    }
}
pub(crate) fn same_subnet_peer(ip: Ipv4Addr, mask: u32, peer: Ipv4Addr) -> bool {
    Lan { ip, mask }.accepts(peer)
}
pub fn local_link(i: &if_addrs::Interface) -> bool {
    let IfAddr::V4(a) = &i.addr else { return false };
    let name = i.name.to_ascii_lowercase();
    (a.ip.is_private() || a.ip.is_link_local())
        && (8..=30).contains(&a.prefixlen)
        && u32::from(a.netmask) == u32::MAX << (32 - a.prefixlen)
        && !i.is_p2p()
        && !i.is_loopback()
        && !matches!(i.oper_status, if_addrs::IfOperStatus::Down)
        && ![
            "utun",
            "tun",
            "tap",
            "tailscale",
            "netbird",
            "wireguard",
            "zerotier",
            "vpn",
        ]
        .iter()
        .any(|s| name.starts_with(s))
}
fn links() -> Vec<Lan> {
    if_addrs::get_if_addrs()
        .unwrap_or_default()
        .iter()
        .filter(|i| local_link(i))
        .filter_map(|i| match &i.addr {
            IfAddr::V4(a) => Some(Lan {
                ip: a.ip,
                mask: a.netmask.into(),
            }),
            _ => None,
        })
        .take(16)
        .collect()
}
pub(crate) fn primary_lan() -> Option<Ipv4Addr> {
    links().into_iter().map(|n| n.ip).find(|ip| ip.is_private())
}
pub(crate) fn shared_space(ip: Ipv4Addr) -> bool {
    u32::from(ip) >> 22 == u32::from(Ipv4Addr::new(100, 64, 0, 0)) >> 22
}
// An address classification is a routing hint. An overlay may itself
// use a relay; the application cannot infer that path from a peer address.
pub fn path_label(ip: std::net::IpAddr) -> &'static str {
    if ip.is_loopback() {
        return "本机";
    }
    if let std::net::IpAddr::V4(a) = ip {
        if links().iter().any(|link| link.accepts(a)) {
            return "局域网";
        }
        if shared_space(a) {
            return "组网地址";
        }
    }
    "指定 IP"
}
fn beacon(os: u32, alias: u32, flags: u32) -> Option<[u8; 16]> {
    if !(1..=2).contains(&os) || !(1000..=9999).contains(&alias) {
        return None;
    }
    let mut bytes = [0; 16];
    bytes[..8].copy_from_slice(MAGIC);
    bytes[8] = os as u8;
    bytes[9] = (flags & MASK) as u8;
    bytes[10..12].copy_from_slice(&(alias as u16).to_be_bytes());
    Some(bytes)
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct Nearby {
    ip: u32,
    alias: u32,
    platform: u32,
    flags: u32,
}

pub struct Browser {
    socket: Arc<Shared>,
    nets: Vec<Lan>,
    entries: Vec<(Nearby, Instant)>,
    renew: Option<Instant>,
}
impl Browser {
    fn receive(&mut self, source: Ipv4Addr, data: &[u8], now: Instant) {
        if data.len() != 16
            || &data[..8] != MAGIC
            || data[12..] != [0; 4]
            || !self.nets.iter().any(|i| i.accepts(source))
            || self.nets.iter().any(|i| i.ip == source)
        {
            return;
        }
        let item = Nearby {
            ip: source.into(),
            alias: u16::from_be_bytes([data[10], data[11]]) as u32,
            platform: data[8].into(),
            flags: data[9].into(),
        };
        if item.flags & !MASK != 0 || beacon(item.platform, item.alias, item.flags).is_none() {
            return;
        }
        if let Some(prev) = self.entries.iter_mut().find(|(e, _)| e.ip == item.ip) {
            *prev = (item, now);
        } else if self.entries.len() < MAX_PEERS {
            self.entries.push((item, now));
        }
    }
    fn read(&mut self, now: Instant) {
        if self.renew.is_some_and(|deadline| now >= deadline) {
            let current = links();
            for net in &current {
                if !self
                    .nets
                    .iter()
                    .any(|n| n.ip == net.ip && n.mask == net.mask)
                {
                    let _ = self.socket.udp.join_multicast_v4(&GROUP, &net.ip);
                    let _ = announce(*net, responder::QUERY);
                }
            }
            self.nets = current;
            self.renew = Some(now + TTL);
        }
        self.entries.retain(|(e, last)| {
            now.saturating_duration_since(*last) < TTL
                && self.nets.iter().any(|n| n.accepts(e.ip.into()))
                && !self.nets.iter().any(|n| n.ip == Ipv4Addr::from(e.ip))
        });
        for (from, bytes, arrived) in self.socket.adverts() {
            if now.saturating_duration_since(arrived) < TTL {
                self.receive(from, &bytes, arrived);
            }
        }
    }
    fn open() -> io::Result<Self> {
        let socket = Shared::open()?;
        let nets = links();
        for net in &nets {
            let _ = socket.udp.join_multicast_v4(&GROUP, &net.ip);
            let _ = announce(*net, responder::QUERY);
        }
        Ok(Self {
            socket,
            nets,
            entries: Vec::new(),
            renew: Some(Instant::now() + TTL),
        })
    }
}
fn announce(net: Lan, bytes: &[u8]) -> io::Result<bool> {
    let socket = UdpSocket::bind((net.ip, 0))?;
    socket.set_nonblocking(true)?;
    socket.set_ttl(1)?;
    socket.set_broadcast(true)?;
    let sent = socket.send_to(bytes, (net.broadcast(), PORT)).is_ok();
    let multicast = socket.set_multicast_ttl_v4(1).is_ok()
        && socket.set_multicast_loop_v4(false).is_ok()
        && SockRef::from(&socket).set_multicast_if_v4(&net.ip).is_ok()
        && socket.send_to(bytes, (GROUP, PORT)).is_ok();
    Ok(sent || multicast)
}

#[no_mangle]
pub extern "C" fn ld_lan_open() -> *mut Browser {
    Browser::open()
        .map(|b| Box::into_raw(Box::new(b)))
        .unwrap_or(ptr::null_mut())
}
#[no_mangle]
pub unsafe extern "C" fn ld_lan_close(handle: *mut Browser) {
    if !handle.is_null() {
        drop(Box::from_raw(handle));
    }
}
#[no_mangle]
pub unsafe extern "C" fn ld_lan_read(handle: *mut Browser, out: *mut Nearby, cap: usize) -> usize {
    if handle.is_null() || out.is_null() {
        return 0;
    }
    let browser = &mut *handle;
    browser.read(Instant::now());
    let mut n = 0;
    for (peer, _) in browser.entries.iter().take(cap) {
        *out.add(n) = *peer;
        n += 1;
    }
    n
}
#[cfg(test)]
mod tests {
    use super::*;
    fn fake(ip: [u8; 4]) -> Browser {
        let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        socket.set_nonblocking(true).unwrap();
        Browser {
            socket: Arc::new(Shared::new(socket)),
            nets: vec![Lan {
                ip: ip.into(),
                mask: 0xffffff00,
            }],
            entries: vec![],
            renew: None,
        }
    }
    #[test]
    fn only_current_local_offers_are_selectable() {
        let mut browser = fake([192, 168, 51, 9]);
        let msg = beacon(1, 1234, TCP_ONLY | VIEW_ONLY | crate::protocol::CLIP).unwrap();
        let now = Instant::now();
        for ip in [
            [192, 168, 50, 8],
            [192, 168, 51, 9],
            [192, 168, 51, 255],
            [192, 168, 51, 0],
            [100, 65, 0, 8],
        ] {
            browser.receive(ip.into(), &msg, now);
        }
        let ip = [192, 168, 51, 13].into();
        for n in 0..16 {
            browser.receive(ip, &msg[..n], now);
        }
        for n in [0, 8, 9, 12, 15] {
            let mut bad = msg;
            bad[n] = 0xff;
            browser.receive(ip, &bad, now);
        }
        assert!(browser.entries.is_empty());
        for _ in 0..3 {
            browser.receive(ip, &msg, now);
        }
        assert_eq!(browser.entries.len(), 1);
        assert_eq!(browser.entries[0].0.flags, MASK);
        assert_eq!(browser.entries[0].0.ip, u32::from(ip));
        browser.read(now + TTL);
        assert!(browser.entries.is_empty());
    }
    #[test]
    fn receives_real_udp_and_obeys_caller_capacity() {
        // Only use loopback. This test sends no LAN advertisements.
        let mut b = fake([127, 0, 0, 2]);
        let sender = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let addr = b.socket.udp.local_addr().unwrap();
        sender.send_to(&beacon(2, 4567, 0).unwrap(), addr).unwrap();
        let mut records = [Nearby {
            ip: 0,
            alias: 0,
            platform: 0,
            flags: 0,
        }; 2];
        for _ in 0..100 {
            if unsafe { ld_lan_read(&mut b, records.as_mut_ptr(), 1) } == 1 {
                break;
            }
            std::thread::sleep(Duration::from_millis(2));
        }
        assert_eq!(records[0].alias, 4567);
        assert_eq!(records[0].ip, 0x7f000001);
        assert_eq!(records[1].alias, 0);
        assert_eq!(unsafe { ld_lan_read(&mut b, records.as_mut_ptr(), 0) }, 0);
    }
}
