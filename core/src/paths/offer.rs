//! Each session uses at most four extra UDP sockets. The same socket
//! carries its LAN and optional public address, probes and encrypted media.
//! Each port is opened for this session only. It is never a login endpoint.
use super::{
    interfaces::{self, Adapter},
    stun,
};
use anyhow::{ensure, Result};
use quinn::AsyncUdpSocket;
use std::{
    io,
    net::{IpAddr, Ipv4Addr, SocketAddr, SocketAddrV4},
    sync::Arc,
    time::{Duration, Instant},
};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

const PORTS: usize = 4;
const PAIRS: usize = 8;
// Accept the original full frame from peers with a larger local budget.
const WIRE_OFFERS: usize = 16;
pub(super) const FIRST: u16 = 49338;
const LAST: u16 = 49345;
const MAPPED: u8 = 4;
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct Offer {
    pub kind: u8,
    pub addr: SocketAddrV4,
}
#[derive(Clone)]
pub(super) struct Local {
    pub nic: Adapter,
    pub direct: Offer,
    pub mapped: Option<Offer>,
    pub io: Arc<dyn AsyncUdpSocket>,
    checked: Instant,
    // A local preference only, never put on the wire or used to grant access.
    selected: Option<SocketAddrV4>,
}
impl Local {
    fn offers(&self) -> impl Iterator<Item = Offer> + '_ {
        let accepted = &self.nic.verified;
        [Some(self.direct), self.mapped]
            .into_iter()
            .flatten()
            .filter(|item| {
                accepted.is_empty() || accepted.iter().any(|(kind, _)| *kind == item.kind)
            })
    }
    // Failed enumeration is not permission to keep advertising every
    // address on a working socket. Keep only the proven endpoint pairs.
    fn retain_verified(
        &self,
        unavailable: &interfaces::Unavailable,
        verified: impl Iterator<Item = (u32, SocketAddrV4, bool)>,
    ) -> Option<Self> {
        let mut accepted = Vec::new();
        let mut selected = None;
        for (route, peer, active) in verified {
            let kind = match route {
                1 if self.nic.kind == interfaces::LAN => self.direct.kind,
                2 if self.nic.kind != interfaces::LAN => self.direct.kind,
                3 if self.mapped.is_some() => MAPPED,
                _ => continue,
            };
            if unavailable.allows(&self.nic, *peer.ip()) {
                accepted.push((kind, peer));
                if active {
                    selected = Some(peer);
                }
            }
        }
        if accepted.is_empty() {
            return None;
        }
        let mut local = self.clone();
        local.nic.verified = accepted.into();
        local.selected = selected;
        Some(local)
    }
    async fn open(nic: Adapter, server: Option<SocketAddrV4>) -> io::Result<Self> {
        let sock = (FIRST..=LAST)
            .find_map(|p| crate::net::udp((nic.ip, p).into()).ok())
            .ok_or(io::ErrorKind::AddrInUse)?;
        // 1 MiB / 512 KiB is about 84 / 42 ms of payload at 100 Mb/s.
        // OS limits may grant less. Leave the primary socket untouched.
        let buffers = socket2::SockRef::from(&sock);
        let _ = buffers.set_recv_buffer_size(1024 * 1024);
        let _ = buffers.set_send_buffer_size(512 * 1024);
        let direct = Offer {
            kind: nic.kind,
            addr: SocketAddrV4::new(nic.ip, sock.local_addr()?.port()),
        };
        // The mapping must belong to this exact socket. Do not recreate
        // it after the query or register a Windows handle with IOCP twice.
        let io = crate::udp::path(sock).await?;
        let mapped = if let Some(server) = server.filter(|_| nic.kind == interfaces::LAN) {
            stun::mapped(io.as_ref(), server)
                .await
                .filter(|a| a.port() >= 1024)
                .map(|addr| Offer { kind: MAPPED, addr })
        } else {
            None
        };
        Ok(Self {
            nic,
            direct,
            mapped,
            io,
            checked: Instant::now(),
            selected: None,
        })
    }
}

#[derive(Default)]
pub(super) struct Inventory {
    provider: Option<(Option<SocketAddrV4>, Instant)>,
    #[cfg(test)]
    pub simulated: (Vec<Local>, bool),
}
impl Inventory {
    async fn server(&mut self) -> Option<SocketAddrV4> {
        if let Some((address, at)) = self.provider {
            if at.elapsed() < Duration::from_secs(120) {
                return address;
            }
        }
        let address = stun::server().await;
        self.provider = Some((address, Instant::now()));
        address
    }
    pub async fn refresh(
        &mut self,
        peer: IpAddr,
        previous: &[Local],
        table: &super::Table,
    ) -> Result<(Vec<Local>, bool)> {
        if peer.is_loopback() {
            #[cfg(test)]
            return Ok(self.simulated.clone());
            #[cfg(not(test))]
            return Ok((vec![], false));
        }
        // Slow VPN status commands must not stall QUIC, input or discovery.
        let (server, networks) = tokio::join!(
            self.server(),
            tokio::task::spawn_blocking(move || (
                crate::overlay::is_relayed(peer),
                interfaces::interfaces()
            )),
        );
        let (relay, nics) = networks?;
        let ports = match nics {
            Ok(nics) => gather(nics, previous, server, table).await,
            Err(unavailable) => {
                // Never bind or start a fresh probe on stale topology.
                // Recheck proof age at every refresh, even for the selected path.
                let now = Instant::now();
                previous
                    .iter()
                    .filter_map(|local| {
                        let verified = table.paths.iter().filter_map(|path| {
                            let SocketAddr::V4(peer) = path.peer else {
                                return None;
                            };
                            if path.local == 0 || !Arc::ptr_eq(&table.ports[path.local], &local.io)
                            {
                                return None;
                            }
                            path.samples.lock().unwrap().quality(now)?;
                            Some((path.kind, peer, table.selected(path)))
                        });
                        local.retain_verified(&unavailable, verified)
                    })
                    .collect()
            }
        };
        Ok((ports, relay))
    }
    #[cfg(test)]
    pub async fn loopback(adapter: u8, relay: bool) -> Self {
        // Two independent, real UDP ports behind synthetic adapters. No
        // system NIC, public service or alias configuration is needed.
        let mut local = Local::open(interfaces::test_adapter(Ipv4Addr::LOCALHOST), None)
            .await
            .unwrap();
        local.nic = interfaces::test_adapter(Ipv4Addr::new(127, 0, 0, adapter));
        Self {
            simulated: (vec![local], relay),
            ..Self::default()
        }
    }
    #[cfg(test)]
    pub fn mapped_fixture(addr: SocketAddrV4, io: Arc<dyn AsyncUdpSocket>) -> Self {
        // Deliberately overlapping private addresses. There is no local
        // route, and the two mapped endpoints exist only in memory.
        let nic = interfaces::test_adapter(Ipv4Addr::LOCALHOST);
        let local = Local {
            direct: Offer {
                kind: 1,
                addr: SocketAddrV4::new(nic.ip, FIRST),
            },
            mapped: Some(Offer { kind: MAPPED, addr }),
            nic,
            io,
            selected: None,
            checked: Instant::now(),
        };
        Self {
            simulated: (vec![local], true),
            ..Self::default()
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum State {
    Selected(SocketAddrV4),
    Live,
    Idle,
}
fn state(table: &super::Table, local: &Local) -> State {
    let mut state = State::Idle;
    for path in &table.paths {
        if path.local == 0 || !Arc::ptr_eq(&table.ports[path.local], &local.io) {
            continue;
        }
        if table.selected(path) {
            return match path.peer {
                SocketAddr::V4(addr) => State::Selected(addr),
                SocketAddr::V6(_) => State::Live,
            };
        }
        if path.live.load(std::sync::atomic::Ordering::Relaxed) {
            state = State::Live;
        }
    }
    state
}

enum Job {
    Open(Adapter),
    Keep(Local),
    Remap(Local),
}

// Old tables retain their sockets until the complete exchange succeeds.
// Budget those first, even when a NIC has just disappeared. Leave a slot
// empty for one refresh if a full inventory needs to replace a dead port.
fn plan(
    nics: Vec<Adapter>,
    previous: &[Local],
    map: bool,
    now: Instant,
    status: impl Fn(&Local) -> State,
) -> Vec<Job> {
    let mut cards: Vec<_> = nics
        .into_iter()
        .map(|nic| {
            let old = previous
                .iter()
                .find(|o| o.nic.ip == nic.ip && o.nic.kind == nic.kind);
            let state = old.map_or(State::Idle, &status);
            (nic, old, state)
        })
        .collect();
    // Preserve the selected NIC and one slot per usable VPN. At most two
    // providers can be present, leaving at least two slots for physical LANs.
    cards.sort_by_key(|(nic, _, state)| {
        (
            !matches!(state, State::Selected(_)),
            nic.kind == interfaces::LAN,
            *state == State::Idle,
            nic.kind,
            nic.ip,
        )
    });
    cards.truncate(PORTS);
    let mut free = PORTS.saturating_sub(previous.len());
    let missing = cards.iter().filter(|(_, old, _)| old.is_none()).count();
    let mut can_swap = free > missing;
    let mut can_retire = free == 0 && missing == 0;
    let mut work = Vec::with_capacity(cards.len());
    for (nic, old, state) in cards {
        let Some(old) = old else {
            if free > 0 {
                free -= 1;
                work.push(Job::Open(nic));
            }
            continue;
        };
        let local = Local {
            nic,
            selected: match state {
                State::Selected(peer) => Some(peer),
                _ => None,
            },
            ..old.clone()
        };
        // Only one fresh STUN socket per cycle, never for an in-use route.
        if map
            && state == State::Idle
            && local.nic.kind == interfaces::LAN
            && now.duration_since(local.checked) >= Duration::from_secs(60)
        {
            if can_swap {
                can_swap = false;
                work.push(Job::Remap(local));
                continue;
            }
            if can_retire {
                can_retire = false;
                continue;
            }
        }
        work.push(Job::Keep(local));
    }
    work
}

async fn gather(
    nics: Vec<Adapter>,
    previous: &[Local],
    server: Option<SocketAddrV4>,
    table: &super::Table,
) -> Vec<Local> {
    let mut jobs = tokio::task::JoinSet::new();
    let mut ports = Vec::with_capacity(PORTS);
    for job in plan(nics, previous, server.is_some(), Instant::now(), |old| {
        state(table, old)
    }) {
        match job {
            Job::Keep(old) => ports.push(old),
            Job::Open(nic) => {
                jobs.spawn(Local::open(nic, server));
            }
            Job::Remap(old) => {
                jobs.spawn(async move {
                    let candidate = Local::open(old.nic.clone(), server).await;
                    match candidate {
                        Ok(new) if new.mapped.is_some() => Ok(new),
                        _ => Ok::<_, io::Error>(Local {
                            checked: Instant::now(),
                            ..old
                        }),
                    }
                });
            }
        }
    }
    while let Some(result) = jobs.join_next().await {
        if let Ok(Ok(local)) = result {
            ports.push(local);
        }
    }
    ports.sort_by_key(|l| (l.nic.kind, l.nic.ip));
    ports
}
pub(super) fn describe(local: &[Local]) -> Vec<Offer> {
    local.iter().flat_map(Local::offers).collect()
}
pub(super) async fn exchange<W: AsyncWrite + Unpin, R: AsyncRead + Unpin>(
    tx: &mut W,
    rx: &mut R,
    ours: &[Offer],
    relayed: bool,
) -> Result<(Vec<Offer>, bool)> {
    ensure!(ours.len() <= WIRE_OFFERS, "本机候选过多");
    let mut buf = Vec::with_capacity(1 + 7 * ours.len());
    buf.push(ours.len() as u8 | if relayed { 0x80 } else { 0 });
    for entry in ours {
        buf.push(entry.kind);
        buf.extend_from_slice(&entry.addr.ip().octets());
        buf.extend_from_slice(&entry.addr.port().to_be_bytes());
    }
    tx.write_all(&buf).await?;
    tx.flush().await?;
    let header = rx.read_u8().await?;
    let n = (header & 0x7f) as usize;
    ensure!(n <= WIRE_OFFERS, "对端候选过多");
    let mut peers = Vec::with_capacity(n);
    for _ in 0..n {
        let kind = rx.read_u8().await?;
        let ip = Ipv4Addr::from(rx.read_u32().await?);
        let addr = SocketAddrV4::new(ip, rx.read_u16().await?);
        let entry = Offer { kind, addr };
        ensure!(
            match kind {
                1..=3 => (FIRST..=LAST).contains(&addr.port()),
                MAPPED => stun::public(addr) && addr.port() >= 1024,
                _ => false,
            } && !peers.iter().any(|o: &Offer| o.addr == entry.addr),
            "无效的网络候选"
        );
        peers.push(entry);
    }
    Ok((peers, relayed || header & 0x80 != 0))
}

pub(super) struct Match {
    pub local: usize,
    pub send: u8,
    pub receive: u8,
    pub destination: SocketAddrV4,
    pub kind: u32,
}
pub(super) fn pairs(local: &[Local], peers: &[Offer]) -> Vec<Match> {
    let inventory: Vec<_> = local.iter().map(|l| l.nic.clone()).collect();
    let mut pairs = Vec::new();
    let mut send = 0u8;
    for (idx, port) in local.iter().enumerate() {
        for us in port.offers() {
            send += 1;
            for (i, p) in peers.iter().enumerate() {
                if p.kind != us.kind
                    || p.addr == us.addr
                    || (!port.nic.verified.is_empty()
                        && !port.nic.verified.contains(&(p.kind, p.addr)))
                {
                    continue;
                }
                let kind = match p.kind {
                    MAPPED if stun::public(p.addr) && p.addr.port() >= 1024 => 3,
                    1..=3 if interfaces::matches(&port.nic, *p.addr.ip(), p.kind, &inventory) => {
                        if p.kind == 1 {
                            1
                        } else {
                            2
                        }
                    }
                    _ => continue,
                };
                pairs.push(Match {
                    local: idx,
                    send,
                    receive: 1 + i as u8,
                    destination: p.addr,
                    kind,
                });
            }
        }
    }
    // Both ends use the same pair order independent of local NIC ordering.
    let source = |p: &Match| {
        if p.kind == 3 {
            local[p.local].mapped.unwrap().addr
        } else {
            local[p.local].direct.addr
        }
    };
    pairs.sort_by_key(|p| {
        let me = source(p);
        (p.kind, me.min(p.destination), me.max(p.destination))
    });
    if pairs.len() <= PAIRS {
        return pairs;
    }
    // Keep a disjoint set first so that one densely connected subnet
    // doesn't displace every public pair. Then fill any spare slots in
    // the same deterministic order on both peers.
    let mut used = Vec::with_capacity(2 * PAIRS);
    let (mut distinct, rest): (Vec<_>, Vec<_>) = pairs.into_iter().partition(|p| {
        let me = source(p);
        if used.contains(&me) || used.contains(&p.destination) {
            return false;
        }
        used.extend([me, p.destination]);
        true
    });
    distinct.extend(rest);
    // A new interface can change the cutoff on a busy subnet. Retain one
    // existing choice only if that exact pair passed the current filters.
    if let Some(i) = distinct
        .iter()
        .position(|p| local[p.local].selected == Some(p.destination))
    {
        if i >= PAIRS {
            distinct.swap(PAIRS - 1, i);
        }
    }
    distinct.truncate(PAIRS);
    distinct
}

#[cfg(test)]
mod tests {
    use super::*;

    async fn cards(base: u8, count: u8) -> Vec<Local> {
        let io = crate::udp::path(crate::net::udp((Ipv4Addr::LOCALHOST, 0).into()).unwrap())
            .await
            .unwrap();
        // One ephemeral loopback port for all records. Only the pure planner
        // sees the synthetic IPs, and none of the addresses receives packets.
        (base..base + count)
            .map(|n| {
                let nic = interfaces::test_adapter([127, 0, 0, n].into());
                Local {
                    direct: Offer {
                        kind: 1,
                        addr: SocketAddrV4::new(nic.ip, FIRST),
                    },
                    mapped: Some(Offer {
                        kind: MAPPED,
                        addr: SocketAddrV4::new([1, 1, 1, n].into(), FIRST),
                    }),
                    io: io.clone(),
                    checked: Instant::now(),
                    selected: None,
                    nic,
                }
            })
            .collect()
    }

    #[tokio::test]
    async fn pairing_cap_preserves_reciprocal_lan_and_public_paths() {
        let (a, b) = tokio::join!(cards(1, 4), cards(11, 4));
        let mut reversed = b;
        reversed.reverse();
        let remote = describe(&reversed);
        let forward = pairs(&a, &remote);
        let back = pairs(&reversed, &describe(&a));
        assert_eq!(forward.len(), 8);
        assert_eq!(back.len(), 8);
        for (f, r) in forward.iter().zip(back) {
            assert_eq!(f.kind, r.kind);
            assert_eq!((f.send, f.receive), (r.receive, r.send));
            assert_eq!(describe(&a)[usize::from(f.send) - 1].addr, r.destination);
            assert_eq!(remote[usize::from(f.receive) - 1].addr, f.destination);
        }
        for i in 0..4 {
            for kind in [1, 3] {
                assert!(forward.iter().any(|p| p.local == i && p.kind == kind));
            }
        }
    }

    #[tokio::test]
    async fn old_ports_count_towards_every_refresh_budget() {
        let mut locals = cards(1, 8).await;
        locals[6].nic.kind = 2;
        locals[7].nic.kind = 3;
        let now = Instant::now() + Duration::from_secs(90);
        for connected in 0..=PORTS {
            let old = &locals[..connected];
            for mask in 0..256 {
                let nics: Vec<_> = locals
                    .iter()
                    .enumerate()
                    .filter(|(i, _)| mask & (1 << i) != 0)
                    .map(|(_, old)| old.nic.clone())
                    .collect();
                for map in [true, false] {
                    let work = plan(nics.clone(), old, map, now, |_| State::Idle);
                    let opening = work.iter().filter(|j| !matches!(j, Job::Keep(_))).count();
                    assert!(work.len() <= 4);
                    assert!(
                        connected + opening <= 4,
                        "old={connected} opening={opening} mask={mask}"
                    );
                    assert!(work.iter().filter(|j| matches!(j, Job::Remap(_))).count() <= 1);
                }
            }
        }
        let all = locals.iter().map(|l| l.nic.clone()).collect();
        let jobs = plan(all, &[], true, now, |_| State::Idle);
        let mut kinds: Vec<_> = jobs
            .iter()
            .map(|j| match j {
                Job::Open(nic) => nic.kind,
                _ => panic!(),
            })
            .collect();
        kinds.sort_unstable();
        assert_eq!(kinds, [1, 1, 2, 3]);
    }

    #[tokio::test]
    async fn rotate_only_one_stale_port_preserving_selected_and_live_paths() {
        let locals = cards(1, 4).await;
        let nics: Vec<_> = locals.iter().map(|l| l.nic.clone()).collect();
        let state = |l: &Local| match l.nic.ip.octets()[3] {
            1 => State::Selected(l.direct.addr),
            2 => State::Live,
            _ => State::Idle,
        };
        let now = Instant::now();
        let fresh = plan(nics.clone(), &locals, true, now, state);
        assert_eq!(fresh.len(), 4);
        assert!(fresh.iter().all(|j| matches!(j, Job::Keep(_))));
        let expired = now + Duration::from_secs(61);
        let retained: Vec<_> = plan(nics.clone(), &locals, true, expired, state)
            .into_iter()
            .map(|job| match job {
                Job::Keep(l) => l,
                _ => panic!("fifth port"),
            })
            .collect();
        assert_eq!(retained.len(), 3);
        assert!(retained
            .iter()
            .any(|l| matches!(state(l), State::Selected(_))));
        assert!(retained.iter().any(|l| state(l) == State::Live));
        let retry = plan(nics, &retained, true, expired, state);
        assert_eq!(retry.len(), 4);
        assert_eq!(
            retry.iter().filter(|j| matches!(j, Job::Open(_))).count(),
            1
        );
        assert!(retry.iter().all(|j| !matches!(j, Job::Remap(_))));
        let nics = retained.iter().map(|l| l.nic.clone()).collect();
        let remap = plan(nics, &retained, true, expired, state);
        assert_eq!(
            remap
                .iter()
                .filter(|job| matches!(job,Job::Remap(l) if state(l)==State::Idle))
                .count(),
            1
        );
    }
    #[tokio::test]
    async fn smaller_local_budget_does_not_break_larger_wire_offers() {
        let offers = describe(&cards(1, 8).await);
        let mut packet = vec![];
        let _ = exchange(&mut packet, &mut &[0u8][..], &offers, true)
            .await
            .unwrap();
        let remote = exchange(&mut vec![], &mut packet.as_slice(), &[], false)
            .await
            .unwrap();
        assert_eq!(remote, (offers, true));
        assert!(exchange(&mut vec![], &mut &[17u8][..], &[], false)
            .await
            .is_err());
    }

    #[tokio::test]
    async fn a_refresh_never_evicts_a_still_eligible_active_pair() {
        let (mut a, mut b) = tokio::join!(cards(1, 4), cards(20, 4));
        a[0].selected = Some(b[3].direct.addr);
        b[3].selected = Some(a[0].direct.addr);
        let to_b = pairs(&a, &describe(&b));
        let to_a = pairs(&b, &describe(&a));
        assert_eq!(to_b.len(), 8);
        assert_eq!(to_a.len(), 8);
        assert!(to_b
            .iter()
            .any(|p| p.local == 0 && p.destination == b[3].direct.addr));
        assert!(to_a
            .iter()
            .any(|p| p.local == 3 && p.destination == a[0].direct.addr));
        let mut changed = describe(&b);
        changed[6].addr.set_ip([127, 0, 1, 11].into());
        a[0].selected = Some(changed[6].addr);
        assert!(!pairs(&a, &changed)
            .iter()
            .any(|p| p.destination == changed[6].addr));
    }

    #[tokio::test]
    async fn failed_enumeration_keeps_only_verified_peers_and_proven_offer_types() {
        let old = cards(1, 1).await;
        let peers = cards(2, 2).await;
        let unavailable =
            interfaces::snapshot(Err(io::ErrorKind::Interrupted.into()), [None, None]).unwrap_err();
        // This socket is selected, but only its LAN address reached peer A.
        // A different peer address/port, and its public mapping, remain disabled.
        let lan = peers[0].direct.addr;
        let live = old[0]
            .retain_verified(&unavailable, [(1, lan, true)].into_iter())
            .unwrap();
        assert!(Arc::ptr_eq(&old[0].io, &live.io));
        assert_eq!(live.selected, Some(lan));
        assert_ne!(live.nic, old[0].nic);
        assert_eq!(describe(std::slice::from_ref(&live)), [old[0].direct]);
        let mut remote = describe(&peers);
        let matches = pairs(std::slice::from_ref(&live), &remote);
        assert_eq!(matches.len(), 1);
        assert_eq!(matches[0].destination, lan);
        remote[0].addr.set_port(FIRST + 1);
        assert!(pairs(std::slice::from_ref(&live), &remote).is_empty());
        assert!(live
            .retain_verified(&unavailable, std::iter::empty())
            .is_none());
        let public = peers[0].mapped.unwrap().addr;
        let mapped = old[0]
            .retain_verified(&unavailable, [(3, public, false)].into_iter())
            .unwrap();
        assert_eq!(
            describe(std::slice::from_ref(&mapped)),
            [old[0].mapped.unwrap()]
        );
        let matches = pairs(&[mapped], &remote);
        assert_eq!(matches.len(), 1);
        assert_eq!((matches[0].send, matches[0].receive), (1, 2));
        // Successful re-enumeration removes the temporary restriction.
        let jobs = plan(
            vec![old[0].nic.clone()],
            &[live],
            false,
            Instant::now(),
            |_| State::Live,
        );
        let Job::Keep(recovered) = &jobs[0] else {
            panic!()
        };
        assert_eq!(recovered.nic, old[0].nic);
        assert_eq!(describe(std::slice::from_ref(recovered)), describe(&old));
    }
}
