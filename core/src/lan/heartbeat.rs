//! Public liveness of a waiting Luma host. A fresh reply is an availability
//! hint only. It cannot authenticate a saved device or grant access.
use super::{MASK, PORT};
use if_addrs::IfAddr;
use ring::rand::{SecureRandom, SystemRandom};
use socket2::SockRef;
use std::{
    collections::{HashMap, HashSet, VecDeque},
    io,
    net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, UdpSocket},
    time::{Duration, Instant},
};

const LIMIT: usize = 320;
const PERIOD: Duration = Duration::from_secs(3);
const WAIT: Duration = Duration::from_secs(2);
const TTL: Duration = Duration::from_secs(7);
const QUERY: &[u8; 8] = b"LUMA4HB?";
const REPLY: &[u8; 8] = b"LUMA4HB!";
const LEN: usize = 32;
const BATCH: u32 = 80;
const COST: Duration = Duration::from_millis(8);

fn ephemeral(port: u16) -> bool {
    port >= 49152 && !(49326..=49330).contains(&port)
}

pub(super) fn is_question(from: SocketAddr, data: &[u8]) -> bool {
    data.len() == LEN
        && data.starts_with(QUERY)
        && data[8..24] != [0; 16]
        && data[24..] == [0; 8]
        && ephemeral(from.port())
}

// The allowlist is applied in both directions, even to manually entered
// history. Never resolve names, walk a subnet, or accept a caller's port.
#[derive(Default)]
struct Scope {
    local: HashSet<IpAddr>,
    reserved: HashSet<Ipv4Addr>,
    checked: Option<Instant>,
    #[cfg(test)]
    loopback: bool,
}

impl Scope {
    fn refresh(&mut self, now: Instant) {
        if self
            .checked
            .is_some_and(|t| now.saturating_duration_since(t) < PERIOD)
        {
            return;
        }
        self.checked = Some(now);
        self.local.clear();
        self.reserved.clear();
        for interface in if_addrs::get_if_addrs().unwrap_or_default() {
            self.local.insert(interface.ip().to_canonical());
            if let IfAddr::V4(a) = interface.addr {
                self.subnet(a.ip, a.netmask);
            }
        }
    }

    fn subnet(&mut self, ip: Ipv4Addr, mask: Ipv4Addr) {
        let mask = u32::from(mask);
        if mask.count_ones() <= 30 {
            self.reserved.insert((u32::from(ip) & mask).into());
            self.reserved.insert((u32::from(ip) | !mask).into());
        }
    }

    fn accepts(&self, ip: IpAddr) -> bool {
        #[cfg(test)]
        if self.loopback && ip.is_loopback() {
            return true;
        }
        if self.local.is_empty() || self.local.contains(&ip) {
            return false;
        }
        match ip {
            IpAddr::V4(v4) => {
                let shared = u32::from(v4) >> 22 == u32::from(Ipv4Addr::new(100, 64, 0, 0)) >> 22;
                (v4.is_private() || v4.is_link_local() || shared)
                    && v4.octets()[3] != 255
                    && !self.reserved.contains(&v4)
            }
            // Link-local v6 needs a scope ID. Only route unique-local peers.
            IpAddr::V6(v6) => v6.is_unique_local(),
        }
    }

    #[cfg(test)]
    fn fixture() -> Self {
        Self {
            checked: Some(Instant::now() + Duration::from_secs(600)),
            local: [IpAddr::from([192, 168, 1, 10])].into(),
            ..Self::default()
        }
    }
}

#[derive(Default)]
pub(super) struct Replies {
    scope: Scope,
    recent: HashMap<IpAddr, Instant>,
}

impl Replies {
    #[cfg(test)]
    pub(super) fn fixture() -> Self {
        let mut scope = Scope::fixture();
        scope.loopback = true;
        Self {
            scope,
            ..Self::default()
        }
    }

    pub(super) fn answer(
        &mut self,
        from: SocketAddr,
        data: &[u8],
        beacon: &[u8; 16],
        now: Instant,
    ) -> Option<[u8; LEN]> {
        if !is_question(from, data) {
            return None;
        }
        self.scope.refresh(now);
        let ip = from.ip();
        if !self.scope.accepts(ip) {
            return None;
        }
        // Sliding per-IP and aggregate caps, in addition to the responder's
        // shared budget. A repeated question cannot amplify traffic.
        self.recent
            .retain(|_, t| now.saturating_duration_since(*t) < Duration::from_secs(1));
        if self.recent.len() >= 24 || self.recent.contains_key(&ip) {
            return None;
        }
        self.recent.insert(ip, now);
        let mut reply = [0; LEN];
        reply[..8].copy_from_slice(REPLY);
        reply[8..24].copy_from_slice(&data[8..24]);
        reply[24..26].copy_from_slice(&beacon[8..10]);
        Some(reply)
    }
}

#[repr(C)]
pub struct HeartbeatEntry {
    pub ip: [u8; 64],
    pub state: u32,
    pub platform: u32,
    pub flags: u32,
}

impl HeartbeatEntry {
    fn address(&self) -> Option<IpAddr> {
        let end = self.ip.iter().position(|b| *b == 0)?;
        Some(
            std::str::from_utf8(&self.ip[..end])
                .ok()?
                .parse::<IpAddr>()
                .ok()?
                .to_canonical(),
        )
    }

    fn update(&mut self, state: u32, platform: u32, flags: u32) {
        self.state = state;
        self.platform = platform;
        self.flags = flags;
    }
}

#[derive(Default)]
struct Peer {
    current: bool,
    first: Option<Instant>,
    sent: Option<Instant>,
    challenge: Option<[u8; 16]>,
    seen: Option<(Instant, u8, u8)>,
}

impl Peer {
    fn report(&self, item: &mut HeartbeatEntry, now: Instant) {
        if let Some((seen, os, flags)) = self.seen {
            if now.saturating_duration_since(seen) < TTL {
                item.update(2, os.into(), flags.into());
            }
        } else if self
            .first
            .is_none_or(|t| now.saturating_duration_since(t) < WAIT)
        {
            // The first timeout starts at transmission, not when waiting
            // in the fair queue for a large directory.
            item.update(1, 0, 0);
        }
    }
}

#[derive(Default)]
struct Schedule {
    peers: HashMap<IpAddr, Peer>,
    order: VecDeque<IpAddr>,
    budget: Duration,
    last: Option<Instant>,
}

impl Schedule {
    fn sync(&mut self, addresses: &[Option<IpAddr>]) {
        for peer in self.peers.values_mut() {
            peer.current = false;
        }
        for &ip in addresses.iter().flatten() {
            self.peers
                .entry(ip)
                .or_insert_with(|| {
                    self.order.push_back(ip);
                    Peer::default()
                })
                .current = true;
        }
        self.peers.retain(|_, p| p.current);
        self.order.retain(|ip| self.peers.contains_key(ip));
    }

    fn dispatch(&mut self, now: Instant, mut send: impl FnMut(IpAddr, &[u8; LEN]) -> bool) {
        let full = COST * BATCH;
        let elapsed = self
            .last
            .replace(now)
            .map_or(full, |t| now.saturating_duration_since(t));
        self.budget = full.min(self.budget.saturating_add(elapsed));
        let random = SystemRandom::new();
        for _ in 0..self.order.len() {
            if self.budget < COST {
                break;
            }
            let ip = self.order.pop_front().unwrap();
            self.order.push_back(ip);
            let peer = self.peers.get_mut(&ip).unwrap();
            if peer
                .sent
                .is_some_and(|t| now.saturating_duration_since(t) < PERIOD)
            {
                continue;
            }
            self.budget -= COST;
            peer.sent = Some(now);
            peer.first.get_or_insert(now);
            peer.challenge = None;
            let mut query = [0; LEN];
            query[..8].copy_from_slice(QUERY);
            if random.fill(&mut query[8..24]).is_ok() && query[8..24] != [0; 16] && send(ip, &query)
            {
                peer.challenge = query[8..24].try_into().ok();
            }
        }
    }

    fn receive(&mut self, now: Instant, from: SocketAddr, port: u16, data: &[u8]) {
        if from.port() != port
            || data.len() != LEN
            || !data.starts_with(REPLY)
            || !(1..=2).contains(&data[24])
            || u32::from(data[25]) & !MASK != 0
            || data[26..] != [0; 6]
        {
            return;
        }
        let Some(peer) = self.peers.get_mut(&from.ip()) else {
            return;
        };
        if peer
            .sent
            .is_some_and(|t| now.saturating_duration_since(t) < WAIT)
            && peer.challenge.is_some_and(|n| n == data[8..24])
        {
            peer.challenge = None;
            peer.seen = Some((now, data[24], data[25]));
        }
    }
}

#[derive(Default)]
pub struct Heartbeat {
    scope: Scope,
    schedule: Schedule,
    sockets: [Option<UdpSocket>; 2],
    #[cfg(test)]
    test_port: Option<u16>,
}

pub(super) fn socket(ip: IpAddr) -> Option<UdpSocket> {
    for _ in 0..16 {
        let sock = UdpSocket::bind((ip, 0)).ok()?;
        if ephemeral(sock.local_addr().ok()?.port()) {
            sock.set_nonblocking(true).ok()?;
            let _ = SockRef::from(&sock).set_recv_buffer_size(256 * 1024);
            return Some(sock);
        }
    }
    None
}

impl Heartbeat {
    #[cfg(test)]
    pub(super) fn loopback(host: SocketAddr) -> Self {
        assert!(host.ip().is_loopback() && host.port() != PORT);
        let mut client = Self {
            scope: Scope::fixture(),
            test_port: Some(host.port()),
            ..Self::default()
        };
        client.scope.loopback = true;
        client.sockets[usize::from(host.is_ipv6())] = Some(socket(host.ip()).unwrap());
        client
    }

    fn poll(&mut self, items: &mut [HeartbeatEntry], now: Instant) {
        let port = PORT;
        #[cfg(test)]
        let port = self.test_port.unwrap_or(port);
        if items.is_empty() {
            self.schedule.sync(&[]);
            self.sockets = [None, None];
            return;
        }
        self.scope.refresh(now);
        let mut ips = [None; LIMIT];
        for (key, item) in ips.iter_mut().zip(items.iter()) {
            *key = item.address().filter(|&ip| self.scope.accepts(ip));
        }
        self.schedule.sync(&ips[..items.len()]);
        for sock in self.sockets.iter().flatten() {
            let mut data = [0; LEN + 1];
            for _ in 0..128 {
                match sock.recv_from(&mut data) {
                    Ok((n, from)) => self.schedule.receive(now, from, port, &data[..n]),
                    Err(e)
                        if matches!(
                            e.kind(),
                            io::ErrorKind::ConnectionReset
                                | io::ErrorKind::ConnectionRefused
                                | io::ErrorKind::Interrupted
                        ) =>
                    {
                        continue
                    }
                    Err(_) => break,
                }
            }
        }
        let mut attempted = [false; 2];
        self.schedule.dispatch(now, |ip, packet| {
            let index = usize::from(ip.is_ipv6());
            let slot = &mut self.sockets[index];
            if slot.is_none() && !attempted[index] {
                attempted[index] = true;
                *slot = socket(if ip.is_ipv6() {
                    Ipv6Addr::UNSPECIFIED.into()
                } else {
                    Ipv4Addr::UNSPECIFIED.into()
                });
            }
            slot.as_ref()
                .is_some_and(|s| matches!(s.send_to(packet, (ip, port)), Ok(LEN)))
        });
        for (ip, item) in ips.iter().zip(items) {
            if let Some(peer) = ip.and_then(|key| self.schedule.peers.get(&key)) {
                peer.report(item, now);
            }
        }
    }
}

#[no_mangle]
pub extern "C" fn ld_heartbeat_open() -> *mut Heartbeat {
    Box::into_raw(Box::default())
}

#[no_mangle]
pub unsafe extern "C" fn ld_heartbeat_poll(
    handle: *mut Heartbeat,
    items: *mut HeartbeatEntry,
    count: usize,
) {
    let items = if items.is_null() || count == 0 {
        &mut []
    } else {
        std::slice::from_raw_parts_mut(items, count.min(LIMIT))
    };
    for item in items.iter_mut() {
        item.update(0, 0, 0);
    }
    if let Some(handle) = handle.as_mut() {
        handle.poll(items, Instant::now());
    }
}

#[no_mangle]
pub unsafe extern "C" fn ld_heartbeat_close(handle: *mut Heartbeat) {
    if !handle.is_null() {
        drop(Box::from_raw(handle));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lan::beacon;
    use crate::protocol::{CLIP, TCP_ONLY, VIEW_ONLY};

    fn entry(text: &str) -> HeartbeatEntry {
        let mut ip = [0; 64];
        ip[..text.len()].copy_from_slice(text.as_bytes());
        HeartbeatEntry {
            ip,
            state: 0,
            platform: 0,
            flags: 0,
        }
    }

    fn report(peer: &Peer, now: Instant) -> (u32, u32, u32) {
        let mut row = entry("");
        peer.report(&mut row, now);
        (row.state, row.platform, row.flags)
    }

    fn query(s: &mut Schedule, now: Instant) -> [u8; LEN] {
        let mut sent = None;
        s.dispatch(now, |_, bytes| {
            assert!(sent.replace(*bytes).is_none());
            true
        });
        sent.unwrap()
    }

    #[test]
    fn numeric_private_unicast_only_excludes_local_mapped_and_directed_broadcasts() {
        let mut scope = Scope::fixture();
        scope.subnet(
            Ipv4Addr::new(192, 168, 1, 10),
            Ipv4Addr::new(255, 255, 255, 128),
        );
        scope.local.insert("fd00::9".parse().unwrap());
        let eligible = |s| entry(s).address().is_some_and(|ip| scope.accepts(ip));
        for allowed in [
            "10.3.1.9",
            "192.168.1.15",
            "172.31.4.8",
            "100.64.0.1",
            "100.127.255.254",
            "169.254.11.3",
            "fd7a:115c:a1e0::3",
            "::ffff:10.0.0.7",
        ] {
            assert!(eligible(allowed), "{allowed}");
        }
        for invalid in [
            "",
            "example.org",
            "10.0.0.7:49328",
            "127.0.0.1",
            "127.12.0.1",
            "::1",
            "::ffff:127.0.0.1",
            "::ffff:192.168.1.10",
            "fd00::9",
            "192.168.1.10",
            "192.168.1.0",
            "192.168.1.127",
            "192.168.1.255",
            "255.255.255.255",
            "::",
            "0.0.0.0",
            "ff02::1",
            "224.0.0.1",
            "239.255.49.127",
            "fe80::1",
            "2001:4860:4860::8888",
            "8.8.8.8",
            "::ffff:8.8.8.8",
            "100.63.2.1",
            "100.128.1.1",
        ] {
            assert!(!eligible(invalid), "{invalid}");
        }
        assert!(!Scope::default().accepts("10.0.0.7".parse().unwrap()));
        let mut malformed = entry("");
        malformed.ip.fill(b'1');
        assert!(malformed.address().is_none());
        malformed.ip[0] = 255;
        malformed.ip[1] = 0;
        assert!(malformed.address().is_none());
    }

    #[test]
    fn same_host_wrong_ports_and_old_replies_cannot_restore_or_extend_liveness() {
        let start = Instant::now();
        let ip = IpAddr::from([100, 88, 11, 24]);
        let other = IpAddr::from([100, 88, 11, 25]);
        let host = SocketAddr::new(ip, PORT);
        let viewer = SocketAddr::from(([100, 80, 0, 1], 55000));
        let mut s = Schedule::default();
        s.sync(&[Some(ip), Some(ip)]);
        let first = query(&mut s, start);
        let b = beacon(2, 3456, TCP_ONLY | VIEW_ONLY | CLIP).unwrap();
        let mut service = Replies::fixture();
        let reply = service.answer(viewer, &first, &b, start).unwrap();
        let ontime = start + Duration::from_millis(500);
        for addr in [SocketAddr::new(ip, PORT + 1), SocketAddr::new(other, PORT)] {
            s.receive(ontime, addr, PORT, &reply);
        }
        s.receive(ontime, host, PORT, &first);
        s.receive(ontime, host, PORT, &reply[..LEN - 1]);
        s.receive(ontime, host, PORT, &[reply.as_slice(), &[1]].concat());
        for index in [0, 7, 8, 23, 24, 25, 26, 31] {
            let mut altered = reply;
            altered[index] ^= 0xff;
            s.receive(ontime, host, PORT, &altered);
        }
        assert_eq!(report(&s.peers[&ip], ontime), (1, 0, 0));
        s.receive(ontime, host, PORT, &reply);
        assert_eq!(report(&s.peers[&ip], ontime), (2, 2, MASK));
        s.receive(ontime + Duration::from_secs(1), host, PORT, &reply);
        let second = query(&mut s, start + PERIOD);
        assert_ne!(&first[8..24], &second[8..24]);
        let late = service.answer(viewer, &second, &b, start + PERIOD).unwrap();
        s.receive(start + PERIOD + WAIT, host, PORT, &late);
        query(&mut s, start + PERIOD * 2);
        s.receive(start + PERIOD * 2, host, PORT, &late);
        s.receive(start + PERIOD * 2, host, PORT, &reply);
        assert_eq!(
            report(&s.peers[&ip], ontime + TTL - Duration::from_millis(1)),
            (2, 2, MASK)
        );
        assert_eq!(report(&s.peers[&ip], ontime + TTL), (0, 0, 0));
        s.sync(&[]);
        s.sync(&[Some(ip)]);
        s.receive(ontime + TTL, host, PORT, &reply);
        assert_eq!(report(&s.peers[&ip], ontime + TTL), (1, 0, 0));
    }

    #[test]
    fn directory_rotation_and_manual_refresh_preserve_deadlines_and_limit_work() {
        let start = Instant::now();
        let mut ips: Vec<_> = (0..LIMIT)
            .map(|i| Some(IpAddr::from([10, 4, (i / 200) as u8, (i % 200 + 1) as u8])))
            .collect();
        let mut s = Schedule::default();
        let mut sent = HashSet::new();
        for tick in 0..4 {
            s.sync(&ips);
            let now = start + Duration::from_millis(tick * 700);
            let before = sent.len();
            s.dispatch(now, |ip, _| sent.insert(ip));
            assert_eq!(sent.len() - before, BATCH as usize);
            ips.reverse();
            s.sync(&ips);
            s.dispatch(now, |_, _| {
                panic!("a second UI poll cannot bypass the budget")
            });
        }
        assert_eq!(sent.len(), LIMIT);
        let first = &s.peers[&ips[0].unwrap()];
        let last = &s.peers[&ips[LIMIT - 1].unwrap()];
        assert_eq!(report(first, start + WAIT), (0, 0, 0));
        assert_eq!(report(last, start + PERIOD), (1, 0, 0));
        s.sync(&[ips[0], ips[0], None]);
        assert_eq!((s.peers.len(), s.order.len()), (1, 1));
        s.dispatch(start + PERIOD, |_, _| false);
        let peer = &s.peers[&ips[0].unwrap()];
        assert!(peer.challenge.is_none());
        assert_eq!(report(peer, start + PERIOD), (0, 0, 0));
    }

    #[test]
    fn replies_are_equal_size_rate_limited_and_restricted_to_well_formed_queries() {
        let mut r = Replies::fixture();
        let b = beacon(1, 1010, VIEW_ONLY).unwrap();
        let start = Instant::now();
        let mut q = [0; LEN];
        q[..8].copy_from_slice(QUERY);
        let from = SocketAddr::from(([10, 0, 0, 1], 55000));
        assert!(r.answer(from, &q, &b, start).is_none());
        q[8..24].fill(19);
        for port in [0, 53, 443, 30000, 49151, 49326, 49327, 49328, 49329, 49330] {
            assert!(r
                .answer(SocketAddr::new(from.ip(), port), &q, &b, start)
                .is_none());
        }
        for addr in ["8.8.8.8:55000", "224.0.0.1:55000", "192.168.1.10:55000"] {
            assert!(r.answer(addr.parse().unwrap(), &q, &b, start).is_none());
        }
        q[31] = 1;
        assert!(r.answer(from, &q, &b, start).is_none());
        q[31] = 0;
        for index in 1..=24 {
            let sender = SocketAddr::from(([10, 0, 0, index], 55000));
            let packet = r.answer(sender, &q, &b, start).unwrap();
            assert_eq!(packet.len(), q.len());
            assert_eq!(packet[8..24], q[8..24]);
            assert_eq!(packet[24..26], b[8..10]);
            assert_eq!(packet[26..], [0; 6]);
            assert!(r
                .answer(SocketAddr::new(sender.ip(), 55001), &q, &b, start)
                .is_none());
        }
        let stranger = SocketAddr::from(([10, 0, 0, 25], 55000));
        assert!(r.answer(stranger, &q, &b, start).is_none());
        assert!(r
            .answer(from, &q, &b, start + Duration::from_secs(1))
            .is_some());
    }

    #[test]
    fn ffi_handles_empty_lists_bad_strings_and_caller_capacity_without_network() {
        assert_eq!(std::mem::size_of::<HeartbeatEntry>(), 76);
        let mut rows: Vec<_> = (0..=LIMIT).map(|_| entry("invalid-ip")).collect();
        for row in &mut rows {
            row.update(2, 1, MASK);
        }
        unsafe {
            let h = ld_heartbeat_open();
            (*h).scope = Scope::fixture();
            ld_heartbeat_poll(h, rows.as_mut_ptr(), rows.len());
            assert!(rows[..LIMIT]
                .iter()
                .all(|r| (r.state, r.platform, r.flags) == (0, 0, 0)));
            assert_eq!(rows[LIMIT].state, 2);
            assert!((*h).sockets.iter().all(Option::is_none));
            ld_heartbeat_poll(h, std::ptr::null_mut(), 0);
            ld_heartbeat_close(h);
            ld_heartbeat_close(std::ptr::null_mut());
        }
    }
}
