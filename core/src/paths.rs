//! Native UDP path selection, active only after the original peer has
//! authenticated and received access. Signalling stays on that connection.
//! Discovered names, directory entries and ping replies never grant access.
pub(crate) mod carrier;
mod interfaces;
mod offer;
mod probe;
mod quality;
mod socket;
mod standby;
mod stun;
mod web;
pub(crate) use web::{web_ports, web_public, WebPort};

use crate::session::Stats;
use anyhow::{ensure, Result};
use probe::{History, Pair, Proof, LARGE};
use quinn::{AsyncUdpSocket, Connection};
pub(crate) use socket::Socket;
use std::{
    net::{IpAddr, SocketAddr},
    sync::{
        atomic::{AtomicBool, AtomicUsize, Ordering::Relaxed},
        Arc, Mutex,
    },
    time::{Duration, Instant},
};
use tokio::{
    io::AsyncReadExt,
    sync::{mpsc, Notify},
    time::{sleep, timeout},
};

#[derive(Copy, Clone, Default, Debug)]
struct Report {
    route: u32,
    count: u32,
    changes: u32,
    origin: u32,
    current: u32,
}
#[derive(Default)]
pub(crate) struct Metrics(Mutex<Report>);
impl Metrics {
    pub(crate) fn web(&self, route: u32, count: u32, changes: u32, origin: u32, current: u32) {
        *self.0.lock().unwrap() = Report {
            route,
            count,
            changes,
            origin,
            current,
        };
    }
    pub fn add_to(&self, stats: &mut Stats) {
        let report = *self.0.lock().unwrap();
        stats.route = report.route;
        stats.routes = report.count;
        stats.switches = report.changes;
        stats.origin_rtt_us = report.origin;
        stats.route_rtt_us = report.current;
        if report.route != 0 {
            stats.netbird = 0;
        }
        if report.route == 4 {
            stats.transport = 2;
        }
    }
}

struct Path {
    local: usize,
    peer: SocketAddr,
    pair: Pair,
    kind: u32,
    samples: Arc<Mutex<History>>,
    live: AtomicBool,
}
impl Path {
    fn new(local: usize, peer: SocketAddr, pair: Pair, kind: u32) -> Self {
        Self {
            local,
            peer,
            pair,
            kind,
            samples: Arc::default(),
            live: (local == 0).into(),
        }
    }
}
struct Table {
    ports: Vec<Arc<dyn AsyncUdpSocket>>,
    paths: Vec<Path>,
    origin_ip: Option<IpAddr>,
    // Before access to media, an entry VPN is allowed to finish signalling.
    forbid_relay: bool,
    blocked: AtomicBool,
    proof: Proof,
    active: AtomicUsize,
}
impl Table {
    fn configure(
        &mut self,
        relayed: bool,
        strict: bool,
        started: bool,
        spare: Option<&standby::Channel>,
    ) {
        if relayed && self.paths[0].kind != 4 {
            self.paths[0].kind = 5;
            // Confirmation with this pair means the peer also received our
            // offer. Blocking earlier can discard a queued QUIC stream write.
            self.paths[0].pair = Pair {
                local: 254,
                remote: 254,
            };
            self.forbid_relay = strict;
            self.blocked.store(strict && started, Relaxed);
        }
        if let Some(io) = spare {
            self.paths.push(Path::new(
                self.ports.len(),
                self.paths[0].peer,
                Pair {
                    local: 255,
                    remote: 255,
                },
                4,
            ));
            self.ports.push(io.clone());
        }
    }
    fn same_overlay(&self, a: usize, b: usize) -> bool {
        let (a, b) = (&self.paths[a], &self.paths[b]);
        matches!((a.kind, b.kind), (0, 2) | (2, 0) | (2, 2))
            && a.peer.ip().to_canonical() == b.peer.ip().to_canonical()
    }
    fn selected(&self, path: &Path) -> bool {
        std::ptr::eq(&self.paths[self.active.load(Relaxed)], path)
    }
    // Adapter lists may change for unrelated reasons. Carry forward only the
    // same session, peer tuple, role and exact local socket. A replacement
    // socket or moved endpoint must prove itself again from scratch.
    fn retain(&mut self, old: &Table) -> bool {
        let mut kept = false;
        for (index, path) in self.paths.iter_mut().enumerate() {
            if let Some(prev) = old.paths.iter().find(|p| {
                p.peer == path.peer
                    && p.kind == path.kind
                    && Arc::ptr_eq(&old.ports[p.local], &self.ports[path.local])
            }) {
                path.samples = prev.samples.clone();
                path.live.store(prev.live.load(Relaxed), Relaxed);
                if old.selected(prev) {
                    self.active.store(index, Relaxed);
                    kept = true;
                }
            }
        }
        kept
    }
    fn new(
        socket: &Socket,
        conn: &Connection,
        host: bool,
        local: &[offer::Local],
        peers: &[offer::Offer],
    ) -> Result<Self> {
        let mut key = zeroize::Zeroizing::new([0; 32]);
        conn.export_keying_material(key.as_mut(), b"EXPORTER-luma-direct-path-v8", &[])
            .map_err(|_| anyhow::anyhow!("无法验证备选路径"))?;
        let mut ports = vec![socket.origin.clone()];
        let mut paths = vec![Path::new(
            0,
            conn.remote_address(),
            Pair {
                local: 0,
                remote: 0,
            },
            if socket.tcp_origin { 4 } else { 0 },
        )];
        for pair in offer::pairs(local, peers) {
            let io = &local[pair.local].io;
            let slot = ports
                .iter()
                .position(|p| Arc::ptr_eq(p, io))
                .unwrap_or_else(|| {
                    ports.push(io.clone());
                    ports.len() - 1
                });
            paths.push(Path::new(
                slot,
                pair.destination.into(),
                Pair {
                    local: pair.send,
                    remote: pair.receive,
                },
                pair.kind,
            ));
        }
        Ok(Self {
            ports,
            paths,
            origin_ip: conn.local_ip(),
            forbid_relay: false,
            blocked: false.into(),
            proof: Proof::new(key.as_ref(), host),
            active: 0.into(),
        })
    }
}

#[derive(Default)]
struct Clock {
    opening_done: bool,
    election: quality::Election,
    round: u32,
    last_change: Option<Instant>,
    switches: u32,
    preparing: bool,
    fast: bool,
}
impl Clock {
    fn replace(&mut self, table: &mut Arc<Table>, mut next: Table, socket: &Socket) {
        // Candidate indices may have moved. Never carry a vote across a
        // replacement, even if the selected route itself survived.
        self.election.reset();
        if !next.retain(table) {
            self.last_change = None;
            if table.active.load(Relaxed) != 0 {
                self.switches = self.switches.saturating_add(1);
            }
        }
        *table = Arc::new(next);
        socket.install(Some(table.clone()));
        self.round = 0;
    }

    fn tick(&mut self, table: &Table, host: bool, now: Instant) -> Report {
        let current = table.active.load(Relaxed);
        let mut ranking = Vec::with_capacity(table.paths.len());
        let mut chosen = None;
        let mut stale = false;
        let mut waiting = false;
        let mut qualifying = false;
        let mut packet = [0; LARGE];
        for (i, path) in table.paths.iter().enumerate() {
            let mut h = path.samples.lock().unwrap();
            let q = h.quality(now);
            if current == i {
                stale = q.is_some_and(|v| h.stalled(now, v, self.fast));
                waiting = q.is_none_or(|v| h.quiet(now, v, 135));
            } else if q.is_none() && h.recent(now) {
                qualifying = true;
            }
            if i == 0 && table.forbid_relay && h.recent(now) {
                table.blocked.store(true, Relaxed);
            }
            path.live.store(i == 0 || q.is_some(), Relaxed);
            if h.chosen && q.is_some() {
                chosen = Some(i);
            }
            ranking.push(q);
            // Both sides send first, from the very port that will carry
            // the video. Limit work for an unreachable or stale address.
            if self.round >= 8 && i != current {
                if h.recent(now) {
                    if q.is_some()
                        && !self.preparing
                        && !self.round.is_multiple_of(if self.fast { 8 } else { 4 })
                    {
                        continue;
                    }
                } else if i != 0
                    && !h.retry_due(now, table.paths[current].kind >= 4 && path.kind < 4)
                {
                    continue;
                }
            }
            if let Some(bytes) =
                h.request(&table.proof, path.pair, now, self.round < 5, &mut packet)
            {
                let source = if i == 0 { table.origin_ip } else { None };
                let _ = socket::raw(table.ports[path.local].as_ref(), path.peer, source, bytes);
            }
        }
        let origin = ranking[0].map_or(0, |q| q.rtt);
        if table.forbid_relay {
            ranking[0] = None;
        }
        let active = ranking.iter().filter(|r| r.is_some()).count();
        self.preparing = waiting && active <= 1;
        self.fast = (active > 1 || qualifying) && ranking[current].is_some_and(|v| v.rtt < 45_000);
        if stale
            && self
                .last_change
                .is_none_or(|t| now.duration_since(t) > Duration::from_millis(270))
            && ranking
                .iter()
                .enumerate()
                .any(|(i, v)| i != current && v.is_some())
        {
            // A failed direct link must pass new probes before it can
            // outrank the standby again. Avoid a flip on old samples.
            table.paths[current].samples.lock().unwrap().requalify();
            ranking[current] = None;
        }
        // Any verified direct UDP path beats a relay or TCP, independent
        // of the latter's apparent RTT. Never hold down an upgrade to UDP.
        let direct = table
            .paths
            .iter()
            .zip(&ranking)
            .any(|(p, q)| p.kind < 4 && q.is_some());
        if direct {
            for (p, q) in table.paths.iter().zip(&mut ranking) {
                if p.kind >= 4 {
                    *q = None;
                }
            }
        }
        let held = self
            .last_change
            .is_some_and(|t| now.duration_since(t) < Duration::from_secs(4));
        // One side elects the path. The other follows its authenticated
        // reply only when it has independently verified the reverse path.
        let next = if host {
            if !self.opening_done
                && current == 0
                && direct
                && table.paths.len() > 1
                && self.round >= 5
            {
                self.opening_done = true;
                self.election.reset();
                quality::from_entry(&ranking)
            } else {
                self.election.poll(current, &mut ranking, held, |i| {
                    table.same_overlay(current, i)
                })
            }
        } else {
            chosen
                .filter(|i| ranking[*i].is_some())
                .unwrap_or_else(|| quality::choose(current, &ranking, true))
        };
        if next != current {
            self.opening_done = true;
            table.active.store(next, Relaxed);
            self.last_change = Some(now);
            self.switches = self.switches.saturating_add(1);
        }
        self.round = self.round.wrapping_add(1);
        Report {
            route: table.paths[next].kind,
            count: active as u32,
            changes: self.switches,
            origin,
            current: ranking[next].map_or(0, |q| q.rtt),
        }
    }
    fn delay(&self) -> Duration {
        Duration::from_millis(if self.round < 8 || self.fast { 45 } else { 100 })
    }
}

pub(crate) struct Selection<'a> {
    socket: Option<Arc<Socket>>,
    metrics: &'a Metrics,
    pub ready: Notify,
    strict: AtomicBool,
    standby: Mutex<Option<Arc<tokio::net::TcpListener>>>,
}
impl Drop for Selection<'_> {
    fn drop(&mut self) {
        // The QUIC driver owns the socket until CONNECTION_CLOSE has
        // drained. A rejoin explicitly detaches paths before socket reuse.
        *self.metrics.0.lock().unwrap() = Report::default();
    }
}
impl<'a> Selection<'a> {
    pub fn new(socket: Option<Arc<Socket>>, metrics: &'a Metrics) -> Self {
        Self {
            socket,
            metrics,
            ready: Notify::new(),
            strict: AtomicBool::new(false),
            standby: Mutex::default(),
        }
    }
    pub fn configure(&mut self, strict: bool, standby: Option<Arc<tokio::net::TcpListener>>) {
        self.strict.store(strict, Relaxed);
        *self.standby.get_mut().unwrap() = standby;
    }
    pub fn strict(&self) -> bool {
        self.strict.load(Relaxed)
    }
    pub fn rejoining(&self) {
        if let Some(s) = &self.socket {
            s.install(None);
        }
    }
    pub async fn run(&self, conn: Option<Connection>, host: bool) -> Result<()> {
        if let (Some(socket), Some(conn)) = (&self.socket, conn) {
            return self
                .monitor(socket, &conn, host, offer::Inventory::default())
                .await;
        }
        std::future::pending().await
    }
    async fn monitor(
        &self,
        socket: &Socket,
        conn: &Connection,
        host: bool,
        mut inventory: offer::Inventory,
    ) -> Result<()> {
        let mut table = Arc::new(Table::new(socket, conn, host, &[], &[])?);
        socket.install(Some(table.clone()));
        let mut clock = Clock::default();
        let mut local = Vec::new();
        let mut peers = Vec::new();
        let (mut tx, mut rx) = if host {
            conn.accept_bi().await?
        } else {
            conn.open_bi().await?
        };
        // Only the controller selects U (direct UDP only). A offers the
        // existing native listener for standby, P has no such listener.
        let listener = self.standby.lock().unwrap().take();
        let mode = if !host && self.strict() {
            b'U'
        } else if !socket.tcp_origin && (!host || listener.is_some()) {
            b'A'
        } else {
            b'P'
        };
        tx.write_all(&[mode]).await?;
        let other = rx.read_u8().await?;
        ensure!(matches!(other, b'P' | b'A' | b'U'), "网络探测协议不匹配");
        let strict = if host { other == b'U' } else { mode == b'U' };
        self.strict.store(strict, Relaxed);
        ensure!(
            !strict || !socket.tcp_origin,
            "仅 UDP 直连模式不能使用 TCP 通道"
        );
        let peer = conn.remote_address().ip().to_canonical();
        let standby = standby::Standby {
            enabled: mode == b'A' && other == b'A',
            request: Notify::new(),
            listener: listener.filter(|_| other == b'A' && mode == b'A'),
            local: socket.local_addr()?,
        };
        let (send, mut receive) = mpsc::channel(1);
        let spare = standby.run(conn, send);
        tokio::pin!(spare);
        let mut backup = None;
        let mut relayed = false;
        let mut first = true;
        let mut started = false;
        let mut request_at = Instant::now() + Duration::from_millis(260);
        let mut warm_at = None;
        let mut retry_seconds = 2;
        loop {
            let snapshot = table.clone();
            let change = async {
                if !first {
                    sleep(Duration::from_secs(24)).await;
                }
                let (list, relay) = inventory.refresh(peer, &local, &snapshot).await?;
                let (remote, relay) = timeout(
                    Duration::from_secs(12),
                    offer::exchange(&mut tx, &mut rx, &offer::describe(&list), relay),
                )
                .await??;
                Ok::<_, anyhow::Error>((list, remote, relay))
            };
            let (list, remote, relay) = {
                tokio::pin!(change);
                loop {
                    let now = Instant::now();
                    let old = clock.switches;
                    let report = clock.tick(&table, host, now);
                    if old != clock.switches {
                        socket.changed();
                    }
                    *self.metrics.0.lock().unwrap() = report;
                    if !host
                        && standby.enabled
                        && backup.is_none()
                        && !first
                        && clock.round >= 6
                        && now >= request_at
                        && (clock.preparing
                            || (report.count == 1 && warm_at.is_some_and(|at| now >= at)))
                    {
                        standby.request.notify_one();
                        request_at = now + Duration::from_secs(retry_seconds);
                        retry_seconds = (retry_seconds * 2).min(30);
                    }
                    // Both ends must verify UDP reachability at QUIC size.
                    // Let independent sockets warm up before starting on a
                    // slower route or on a last-resort transport.
                    if !first
                        && !started
                        && report.current > 0
                        && (table.paths.len() == 1 || clock.round >= 6)
                        && (host
                            || table.paths[table.active.load(Relaxed)]
                                .samples
                                .lock()
                                .unwrap()
                                .chosen)
                    {
                        if table.forbid_relay {
                            table.blocked.store(true, Relaxed);
                        }
                        started = true;
                        clock.opening_done = true;
                        // Warm at most one spare, and only if every other
                        // direct route is unavailable. No video is sent over it.
                        warm_at = Some(now + Duration::from_millis(1000));
                        self.ready.notify_one();
                    }
                    tokio::select! {
                        r=&mut change=>break r?,
                        r=&mut spare=>return r,
                        Some(channel)=receive.recv()=>{
                            backup=channel;
                            request_at=Instant::now()+Duration::from_millis(350);
                            retry_seconds=2;
                            let mut fresh = Table::new(socket, conn, host, &local, &peers)?;
                            fresh.configure(relayed,strict,started,backup.as_ref());
                            clock.replace(&mut table,fresh,socket);
                        },
                        _=sleep(clock.delay())=>{},
                    }
                }
            };
            let relay = relay || (strict && relayed);
            if offer::describe(&list) != offer::describe(&local)
                || remote != peers
                || relayed != relay
                || !local.iter().map(|l| &l.nic).eq(list.iter().map(|l| &l.nic))
            {
                let mut fresh = Table::new(socket, conn, host, &list, &remote)?;
                fresh.configure(relay, strict, started, backup.as_ref());
                clock.replace(&mut table, fresh, socket);
            }
            relayed = relay;
            first = false;
            local = list;
            peers = remote;
        }
    }
}

#[cfg(test)]
mod tests;
