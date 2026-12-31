//! Optional local NetBird and Tailscale inventories. No network probes.
use std::net::{IpAddr, Ipv4Addr};
#[derive(PartialEq, Eq, Clone, Copy, Debug)]
enum Source {
    NetBird = 1,
    Tailscale = 2,
}
#[derive(Clone, Debug)]
struct Peer {
    ip: IpAddr,
    name: String,
    source: Source,
    online: bool,
}
use serde_json::Value;
use std::{
    collections::BTreeMap,
    io::Read,
    path::PathBuf,
    process::{Command, Stdio},
    sync::{mpsc, Arc, Mutex},
    thread,
    time::{Duration, Instant},
};
const LIMIT: usize = 4 * 1024 * 1024;
fn addr(v: &Value) -> Option<IpAddr> {
    let ip = v
        .as_str()?
        .split('/')
        .next()?
        .trim()
        .parse::<IpAddr>()
        .ok()?;
    let ip = if let IpAddr::V6(v6) = ip {
        v6.to_ipv4_mapped().map(IpAddr::V4).unwrap_or(ip)
    } else {
        ip
    };
    if ip.is_loopback()
        || ip.is_multicast()
        || ip.is_unspecified()
        || matches!(ip,IpAddr::V4(v) if v.is_broadcast() || v.is_link_local())
        || matches!(ip,IpAddr::V6(v) if v.is_unicast_link_local())
    {
        return None;
    }
    Some(ip)
}
fn label(v: &Value) -> String {
    v.as_str()
        .unwrap_or_default()
        .split('.')
        .next()
        .unwrap_or_default()
        .chars()
        .filter(|c| c.is_alphanumeric() || matches!(*c, '-' | '_'))
        .take(24)
        .collect()
}
fn parse(source: Source, data: &[u8]) -> Vec<Peer> {
    if data.len() > LIMIT {
        return Vec::new();
    }
    let Ok(status) = serde_json::from_slice::<Value>(data) else {
        return Vec::new();
    };
    let mut own = Vec::new();
    let mut out = Vec::new();
    match source {
        Source::NetBird => {
            own.extend(addr(&status["netbirdIp"]));
            own.extend(addr(&status["netbirdIpv6"]));
            if let Some(entries) = status["peers"]["details"].as_array() {
                for peer in entries {
                    if let Some(ip) = addr(&peer["netbirdIp"])
                        .or_else(|| addr(&peer["netbirdIpv6"]))
                        .filter(|a| !own.contains(a))
                    {
                        out.push(Peer {
                            ip,
                            source,
                            name: label(&peer["fqdn"]),
                            online: peer["status"]
                                .as_str()
                                .is_some_and(|s| s.eq_ignore_ascii_case("connected")),
                        });
                    }
                }
            }
        }
        Source::Tailscale => {
            if status["BackendState"]
                .as_str()
                .is_some_and(|s| s != "Running")
            {
                return out;
            }
            if let Some(local) = status["Self"]["TailscaleIPs"].as_array() {
                own.extend(local.iter().filter_map(addr))
            }
            if let Some(entries) = status["Peer"].as_object() {
                for peer in entries.values() {
                    let Some(ips) = peer["TailscaleIPs"].as_array() else {
                        continue;
                    };
                    if let Some(ip) = ips
                        .iter()
                        .filter_map(addr)
                        .filter(|a| !own.contains(a))
                        .min_by_key(IpAddr::is_ipv6)
                    {
                        let mut name = label(&peer["HostName"]);
                        if name.is_empty() {
                            name = label(&peer["DNSName"])
                        }
                        out.push(Peer {
                            ip,
                            source,
                            name,
                            online: peer["Online"].as_bool().unwrap_or(false),
                        });
                    }
                }
            }
        }
    }
    out.sort_by_key(|x| (!x.online, x.ip));
    let mut seen = std::collections::HashSet::new();
    out.retain(|p| seen.insert(p.ip));
    out.truncate(256);
    out
}

fn bins(source: Source) -> Vec<PathBuf> {
    #[cfg(target_os = "macos")]
    let paths = match source {
        Source::NetBird => vec![
            "/Applications/NetBird.app/Contents/MacOS/netbird",
            "/usr/local/bin/netbird",
            "/opt/homebrew/bin/netbird",
        ],
        Source::Tailscale => vec![
            "/usr/local/bin/tailscale",
            "/opt/homebrew/bin/tailscale",
            "/Applications/Tailscale.app/Contents/MacOS/Tailscale",
        ],
    };
    #[cfg(windows)]
    let paths = match source {
        Source::NetBird => vec![
            r"C:\Program Files\NetBird\netbird.exe",
            r"C:\Program Files\NetBird\bin\netbird.exe",
        ],
        Source::Tailscale => vec![r"C:\Program Files\Tailscale\tailscale.exe"],
    };
    #[cfg(not(any(windows, target_os = "macos")))]
    let paths = match source {
        Source::NetBird => vec!["/usr/bin/netbird"],
        Source::Tailscale => vec!["/usr/bin/tailscale"],
    };
    paths.into_iter().map(PathBuf::from).collect()
}
// Only read the installed client's local status. Never pass a peer's data as a command.
fn read_status(source: Source) -> Option<Vec<Peer>> {
    Some(parse(source, &read_json(source)?))
}
// This future is cancelled with the transport. The local CLI never receives
// an address as an argument, and only the two-valued result leaves the task.
pub async fn observe_route(peer: IpAddr, result: &std::sync::atomic::AtomicU32) {
    if !matches!(peer,IpAddr::V4(ip) if crate::lan::shared_space(ip)) {
        return std::future::pending().await;
    }
    loop {
        let path = tokio::task::spawn_blocking(move || routes().netbird(peer))
            .await
            .ok()
            .flatten();
        result.store(
            path.unwrap_or_default(),
            std::sync::atomic::Ordering::Relaxed,
        );
        if path.is_none() {
            return std::future::pending().await;
        }
        tokio::time::sleep(Duration::from_secs(30)).await;
    }
}
fn read_json(source: Source) -> Option<Vec<u8>> {
    read_json_until(source, Instant::now() + Duration::from_millis(2500))
}
fn read_json_until(source: Source, deadline: Instant) -> Option<Vec<u8>> {
    for exe in bins(source) {
        if Instant::now() >= deadline {
            break;
        }
        if !exe.is_file() {
            continue;
        }
        if let Some(data) = command(exe, deadline) {
            if serde_json::from_slice::<Value>(&data).is_ok_and(|v| v.is_object()) {
                return Some(data);
            }
        }
    }
    None
}
fn command(exe: PathBuf, deadline: Instant) -> Option<Vec<u8>> {
    let mut cmd = Command::new(exe);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(0x08000000);
    }
    let mut child = cmd
        .args(["status", "--json"])
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .ok()?;
    let pipe = child.stdout.take()?;
    let (tx, rx) = mpsc::sync_channel(1);
    let result = thread::Builder::new()
        .name("luma-vpn-status".into())
        .spawn(move || {
            let mut data = Vec::new();
            if pipe.take((LIMIT + 1) as u64).read_to_end(&mut data).is_ok() && data.len() <= LIMIT {
                let _ = tx.send(data);
            }
        });
    let peers = if result.is_ok() {
        rx.recv_timeout(deadline.saturating_duration_since(Instant::now()))
            .ok()
    } else {
        None
    };
    if peers.is_none() {
        let _ = child.kill();
    }
    let until = Instant::now() + Duration::from_millis(250);
    loop {
        if let Ok(Some(code)) = child.try_wait() {
            return peers.filter(|_| code.success());
        }
        if Instant::now() >= until {
            let _ = child.kill();
            let _ = child.wait();
            return None;
        }
        thread::sleep(Duration::from_millis(10));
    }
}
fn local_ip(source: Source, data: &[u8]) -> Option<IpAddr> {
    let v = serde_json::from_slice::<Value>(data).ok()?;
    match source {
        Source::NetBird => addr(&v["netbirdIp"]).or_else(|| addr(&v["netbirdIpv6"])),
        Source::Tailscale => {
            if v["BackendState"].as_str() != Some("Running") {
                return None;
            }
            v["Self"]["TailscaleIPs"]
                .as_array()?
                .iter()
                .filter_map(addr)
                .min_by_key(IpAddr::is_ipv6)
        }
    }
}

#[derive(Copy, Clone, Eq, PartialEq)]
enum Link {
    Direct,
    Relayed,
    Unknown,
    Unavailable,
}
fn link(source: Source, p: &Value) -> Link {
    match source {
        Source::NetBird => {
            if !p["status"]
                .as_str()
                .is_some_and(|v| v.eq_ignore_ascii_case("connected"))
            {
                return Link::Unavailable;
            }
            match p["connectionType"].as_str() {
                Some("Relayed") => Link::Relayed,
                Some("P2P") => Link::Direct,
                _ => Link::Unknown,
            }
        }
        Source::Tailscale => {
            if p["Online"] != true {
                return Link::Unavailable;
            }
            // Mirror Tailscale's cmd/tailscale/cli/status.go. Relay is also
            // populated on direct and idle peers. Missing CurAddr is unknown.
            if p["Active"] != true || p["CurAddr"].as_str() != Some("") {
                return Link::Unknown;
            }
            if ["PeerRelay", "Relay"]
                .iter()
                .any(|s| p[*s].as_str().is_some_and(|v| !v.trim().is_empty()))
            {
                Link::Relayed
            } else {
                Link::Unknown
            }
        }
    }
}

#[derive(Default)]
struct Provider {
    own: Vec<IpAddr>,
    peers: BTreeMap<IpAddr, Link>,
}
impl Provider {
    fn parse(source: Source, data: &[u8]) -> Option<Self> {
        if data.len() > LIMIT {
            return None;
        }
        let status = serde_json::from_slice::<Value>(data).ok()?;
        let mut state = Self::default();
        let mut add = |ip, path| {
            // Ambiguous addresses cannot establish a route or be a candidate.
            state
                .peers
                .entry(ip)
                .and_modify(|v| *v = Link::Unavailable)
                .or_insert(path);
        };
        match source {
            Source::NetBird => {
                state.own.extend(addr(&status["netbirdIp"]));
                state.own.extend(addr(&status["netbirdIpv6"]));
                for p in status["peers"]["details"].as_array().into_iter().flatten() {
                    for ip in [addr(&p["netbirdIp"]), addr(&p["netbirdIpv6"])]
                        .into_iter()
                        .flatten()
                    {
                        add(ip, link(source, p));
                    }
                }
            }
            Source::Tailscale => {
                if status["BackendState"] != "Running" {
                    return None;
                }
                state.own.extend(
                    status["Self"]["TailscaleIPs"]
                        .as_array()?
                        .iter()
                        .filter_map(addr),
                );
                if let Some(peers) = status["Peer"].as_object() {
                    for p in peers.values() {
                        if let Some(ips) = p["TailscaleIPs"].as_array() {
                            for ip in ips.iter().filter_map(addr) {
                                add(ip, link(source, p));
                            }
                        }
                    }
                }
            }
        }
        (!state.own.is_empty()).then_some(state)
    }
}

#[derive(Default)]
struct Routes([Provider; 2]);
impl Routes {
    fn unique(&self, peer: IpAddr) -> Option<(usize, Link)> {
        let peer = peer.to_canonical();
        if self.0.iter().any(|s| s.own.contains(&peer)) {
            return None;
        }
        match self.0.each_ref().map(|s| s.peers.get(&peer).copied()) {
            [Some(path), None] => Some((0, path)),
            [None, Some(path)] => Some((1, path)),
            _ => None,
        }
    }
    fn netbird(&self, peer: IpAddr) -> Option<u32> {
        match self.unique(peer) {
            Some((0, Link::Direct)) => Some(1),
            Some((0, Link::Relayed)) => Some(2),
            _ => None,
        }
    }
    fn relayed(&self, peer: IpAddr) -> bool {
        matches!(self.unique(peer), Some((_, Link::Relayed)))
    }
    fn candidates(&self, index: usize) -> Option<(Ipv4Addr, Vec<Ipv4Addr>)> {
        let provider = &self.0[index];
        let v4 = |ip: &IpAddr| match ip {
            IpAddr::V4(ip) => Some(*ip),
            _ => None,
        };
        let local = provider.own.iter().find_map(v4)?;
        let peers = provider
            .peers
            .keys()
            .filter(|ip| matches!(self.unique(**ip), Some((_, Link::Direct | Link::Unknown))))
            .filter_map(v4)
            .take(256)
            .collect();
        Some((local, peers))
    }
}

// The session and its interface inventory can request the same snapshot
// concurrently. Retain only address and route evidence, never CLI output.
fn routes() -> Arc<Routes> {
    static CACHE: Mutex<Option<(Instant, Arc<Routes>)>> = Mutex::new(None);
    let mut cache = CACHE.lock().unwrap();
    if let Some((at, result)) = cache.as_ref() {
        if at.elapsed() < Duration::from_secs(1) {
            return result.clone();
        }
    }
    let deadline = Instant::now() + Duration::from_millis(1350);
    let read = |source| read_json_until(source, deadline).and_then(|d| Provider::parse(source, &d));
    let current = thread::scope(|scope| {
        let nb = thread::Builder::new()
            .name("luma-path-status".into())
            .spawn_scoped(scope, || read(Source::NetBird))
            .ok();
        let ts = read(Source::Tailscale);
        let nb = nb.and_then(|t| t.join().ok().flatten());
        Arc::new(Routes([nb.unwrap_or_default(), ts.unwrap_or_default()]))
    });
    *cache = Some((Instant::now(), current.clone()));
    current
}

// False also covers unknown status. It must never be reported as proof of P2P.
pub(crate) fn is_relayed(peer: IpAddr) -> bool {
    let peer = peer.to_canonical();
    if peer.is_loopback() || peer.is_unspecified() || peer.is_multicast() {
        return false;
    }
    routes().relayed(peer)
}

pub(crate) fn route_peers() -> [Option<(Ipv4Addr, Vec<Ipv4Addr>)>; 2] {
    let routes = routes();
    [routes.candidates(0), routes.candidates(1)]
}

// Do not wait for a VPN process on the UI thread. A local address is only
// a candidate. Before each bind the OS interface inventory must agree.
#[derive(Default)]
struct Local {
    resolved: bool,
    requested: Option<Instant>,
    ip: Option<IpAddr>,
}
static LOCAL: std::sync::LazyLock<[Mutex<Local>; 2]> = std::sync::LazyLock::new(Default::default);
#[no_mangle]
pub unsafe extern "C" fn ld_provider_local(provider: u32, out: *mut u8, capacity: usize) -> usize {
    if out.is_null() || capacity < 2 {
        return 0;
    }
    if provider == 0 {
        if let Some(ip) = crate::lan::primary_lan() {
            let s = ip.to_string();
            if s.len() < capacity {
                put(std::slice::from_raw_parts_mut(out, capacity), &s);
                *out.add(s.len()) = 0;
                return s.len();
            }
        }
        return 0;
    }
    let source = match provider {
        1 => Source::NetBird,
        2 => Source::Tailscale,
        _ => return 0,
    };
    let slot = &LOCAL[provider as usize - 1];
    let mut local = slot.lock().unwrap();
    let refresh = if local.ip.is_some() {
        Duration::from_secs(30)
    } else {
        Duration::from_secs(4)
    };
    if local.requested.is_none_or(|when| when.elapsed() >= refresh) {
        local.requested = Some(Instant::now());
        let _ = thread::Builder::new()
            .name("luma-interface".into())
            .spawn(move || {
                let ip = read_json(source)
                    .and_then(|s| local_ip(source, &s))
                    .or_else(|| {
                        // Windows tunnel adapters normally use the provider name.
                        // Never treat an arbitrary utun number or CGNAT address as proof.
                        let name = match source {
                            Source::NetBird => "netbird",
                            Source::Tailscale => "tailscale",
                        };
                        let mut matches = if_addrs::get_if_addrs().ok()?.into_iter().filter(|i| {
                            i.name.eq_ignore_ascii_case(name)
                                && !i.is_loopback()
                                && !i.is_link_local()
                                && !i.ip().is_unspecified()
                                && i.ip().is_ipv4()
                        });
                        let ip = matches.next()?.ip();
                        matches.next().is_none().then_some(ip)
                    });
                let mut state = slot.lock().unwrap();
                state.ip = ip;
                state.resolved = true;
            });
    }
    if !local.resolved {
        *out = b'?';
        *out.add(1) = 0;
        return 1;
    }
    if let Some(ip) = local.ip {
        let s = ip.to_string();
        if s.len() < capacity {
            let buf = std::slice::from_raw_parts_mut(out, capacity);
            buf[..s.len()].copy_from_slice(s.as_bytes());
            buf[s.len()] = 0;
            return s.len();
        }
    }
    0
}

#[derive(Default)]
struct Cache {
    when: Option<Instant>,
    rows: Vec<Peer>,
}
pub struct Directory {
    cache: Arc<Mutex<Cache>>,
}
#[repr(C)]
pub struct Row {
    ip: [u8; 48],
    label: [u8; 104],
    provider: u32,
    online: u32,
}
fn put(out: &mut [u8], s: &str) {
    let n = s.len().min(out.len() - 1);
    out[..n].copy_from_slice(&s.as_bytes()[..n]);
}
#[no_mangle]
pub extern "C" fn ld_directory_open() -> *mut Directory {
    Box::into_raw(Box::new(Directory {
        cache: Arc::default(),
    }))
}
#[no_mangle]
pub unsafe extern "C" fn ld_directory_close(d: *mut Directory) {
    if !d.is_null() {
        drop(Box::from_raw(d))
    }
}
#[no_mangle]
pub unsafe extern "C" fn ld_directory_read(
    d: *mut Directory,
    out: *mut Row,
    capacity: usize,
) -> usize {
    if out.is_null() || capacity == 0 || d.is_null() {
        return 0;
    }
    let c = &(*d).cache;
    let Ok(mut cache) = c.try_lock() else {
        return 0;
    };
    if cache
        .when
        .is_none_or(|at| at.elapsed() > Duration::from_secs(12))
    {
        cache.when = Some(Instant::now());
        let weak = Arc::downgrade(c);
        let _ = thread::Builder::new()
            .name("luma-vpn".into())
            .spawn(move || {
                let mut all = Vec::new();
                for source in [Source::NetBird, Source::Tailscale] {
                    if weak.strong_count() == 0 {
                        return;
                    }
                    if let Some(peers) = read_status(source) {
                        all.extend(peers)
                    }
                }
                all.sort_by_key(|p| !p.online);
                if let Some(active) = weak.upgrade() {
                    if let Ok(mut data) = active.lock() {
                        data.rows = all
                    }
                }
            });
    }
    let n = capacity.min(cache.rows.len());
    for (i, p) in cache.rows.iter().take(n).enumerate() {
        let mut row = Row {
            ip: [0; 48],
            label: [0; 104],
            provider: p.source as u32,
            online: u32::from(p.online),
        };
        put(&mut row.ip, &p.ip.to_string());
        put(&mut row.label, &p.name);
        out.add(i).write(row);
    }
    n
}
#[cfg(test)]
mod tests {
    use super::*;
    fn fixture(nb: &[u8], ts: &[u8]) -> Routes {
        Routes([
            Provider::parse(Source::NetBird, nb).unwrap_or_default(),
            Provider::parse(Source::Tailscale, ts).unwrap_or_default(),
        ])
    }
    #[test]
    fn path_candidates_require_local_and_online_ips_from_one_provider() {
        let nb = br#"{"netbirdIp":"100.70.1.2/16","peers":{"details":[
            {"netbirdIp":"100.70.1.2","status":"Connected"},
            {"netbirdIp":"100.70.1.3","status":"Connected","fqdn":"10.0.0.14","iceCandidateEndpoint":"10.0.0.16"},
            {"netbirdIp":"100.70.1.4","status":"Disconnected"},
            {"netbirdIpv6":"fd01::4","status":"Connected"}
        ]}}"#;
        let ts = br#"{"BackendState":"Running","Self":{"TailscaleIPs":["fd00::2","100.70.1.2"]},
            "Peer":{"one":{"Online":true,"TailscaleIPs":["100.70.1.3"]},
            "two":{"Online":false,"TailscaleIPs":["100.70.1.5"]}}}"#;
        let pair = (
            Ipv4Addr::new(100, 70, 1, 2),
            vec![Ipv4Addr::new(100, 70, 1, 3)],
        );
        assert_eq!(fixture(nb, &[]).candidates(0), Some(pair.clone()));
        assert_eq!(fixture(&[], ts).candidates(1), Some(pair));
        assert_eq!(fixture(ts, nb).candidates(1), None);
        assert_eq!(fixture(ts, nb).candidates(0), None);
        let down = br#"{"BackendState":"Stopped","Self":{"TailscaleIPs":["100.70.1.2"]}}"#;
        assert_eq!(fixture(&[], down).candidates(1), None);
    }
    #[test]
    fn netbird_path_requires_the_actual_transport_peer() {
        let data = br#"{"netbirdIp":"100.70.1.2/16","peers":{"details":[
        {"netbirdIp":"100.70.1.3/16","status":"Connected","connectionType":"Relayed"},
        {"netbirdIp":"100.70.1.4","status":"Connected","connectionType":"P2P"},
        {"netbirdIp":"100.70.1.5","status":"Disconnected","connectionType":"Relayed"},
        {"netbirdIp":"100.70.1.6","status":"Connected","connectionType":"Unknown"},
        {"netbirdIp":"100.70.1.7","status":"Connected","connectionType":"P2P"},
        {"netbirdIp":"100.70.1.7","status":"Connected","connectionType":"Relayed"}
        ]}}"#;
        let routes = fixture(data, &[]);
        let path = |n| routes.netbird(IpAddr::from([100, 70, 1, n]));
        assert_eq!(path(3), Some(2));
        assert_eq!(path(4), Some(1));
        for n in [1, 2, 5, 6, 7] {
            assert_eq!(path(n), None);
        }
        assert!(routes.relayed(IpAddr::from([100, 70, 1, 3])));
        for n in [1, 2, 4, 5, 6, 7] {
            assert!(!routes.relayed(IpAddr::from([100, 70, 1, n])));
        }
        assert_eq!(
            routes.candidates(0).unwrap().1,
            [Ipv4Addr::new(100, 70, 1, 4), Ipv4Addr::new(100, 70, 1, 6)]
        );
    }
    #[test]
    fn tailscale_requires_known_active_relay_on_the_exact_unique_peer() {
        let ts = br#"{"BackendState":"Running","Self":{"TailscaleIPs":["100.70.1.2"]},"Peer":{
            "derp":{"Online":true,"Active":true,"Relay":"sea","CurAddr":"","TailscaleIPs":["100.70.1.3","fd01::3"]},
            "direct":{"Online":true,"Active":true,"Relay":"sea","CurAddr":"host:port","TailscaleIPs":["100.70.1.4"]},
            "idle":{"Online":true,"Active":false,"Relay":"sea","CurAddr":"","TailscaleIPs":["100.70.1.5"]},
            "peer":{"Online":true,"Active":true,"PeerRelay":"host:port:vni:3","CurAddr":"","TailscaleIPs":["100.70.1.6"]},
            "offline":{"Online":false,"Active":true,"Relay":"sea","CurAddr":"","TailscaleIPs":["100.70.1.7"]},
            "missing":{"Online":true,"Active":true,"Relay":"sea","TailscaleIPs":["100.70.1.8"]},
            "ambiguous1":{"Online":true,"Active":true,"Relay":"sea","CurAddr":"","TailscaleIPs":["100.70.1.9"]},
            "ambiguous2":{"Online":true,"Active":true,"CurAddr":"host:port","TailscaleIPs":["100.70.1.9"]},
            "unknown":{"Online":true,"Relay":"sea","TailscaleIPs":["100.70.1.10"]},
            "self":{"Online":true,"Active":true,"Relay":"sea","CurAddr":"","TailscaleIPs":["100.70.1.2"]}
        }}"#;
        let routes = fixture(&[], ts);
        let ip = |n| Ipv4Addr::new(100, 70, 1, n);
        for n in 1..=10 {
            assert_eq!(routes.relayed(ip(n).into()), matches!(n, 3 | 6));
            assert_eq!(routes.netbird(ip(n).into()), None);
        }
        assert!(routes.relayed("fd01::3".parse().unwrap()));
        assert!(routes.relayed(ip(3).to_ipv6_mapped().into()));
        assert_eq!(
            routes.candidates(1).unwrap().1,
            [ip(4), ip(5), ip(8), ip(10)]
        );
        let nb = br#"{"netbirdIp":"100.70.1.12","peers":{"details":[
           {"netbirdIp":"100.70.1.3","status":"Connected","connectionType":"P2P"}]}}"#;
        let both = fixture(nb, ts);
        assert!(!both.relayed(ip(3).into()));
        assert_eq!(both.netbird(ip(3).into()), None);
        assert!(both.candidates(0).unwrap().1.is_empty());
        assert!(!both.candidates(1).unwrap().1.contains(&ip(3)));
    }
    #[test]
    fn provider_binding_uses_only_the_local_vpn_address() {
        let nb =
            br#"{"netbirdIp":"100.70.1.5/16","peers":{"details":[{"netbirdIp":"100.70.1.6"}]}}"#;
        assert_eq!(
            local_ip(Source::NetBird, nb).unwrap().to_string(),
            "100.70.1.5"
        );
        assert_eq!(local_ip(Source::Tailscale, nb), None);
        let ts = br#"{"BackendState":"Running","Self":{"TailscaleIPs":["fd7a::5","100.70.4.6"]}}"#;
        assert_eq!(
            local_ip(Source::Tailscale, ts).unwrap().to_string(),
            "100.70.4.6"
        );
        let down = br#"{"BackendState":"Stopped","Self":{"TailscaleIPs":["100.70.4.6"]}}"#;
        assert_eq!(local_ip(Source::Tailscale, down), None);
        let peer_only = br#"{"Peer":{"a":{"TailscaleIPs":["100.70.4.6"]}}}"#;
        assert_eq!(local_ip(Source::Tailscale, peer_only), None);
    }
    #[test]
    fn netbird_never_uses_endpoint_dns_or_self_as_a_connection_target() {
        let data=br#"{"netbirdIp":"100.87.1.5/16","peers":{"details":[
            {"netbirdIp":"100.87.1.5","status":"Connected","fqdn":"this.site"},
            {"netbirdIp":"100.87.1.12","status":"Disconnected","fqdn":"office.net"},
            {"netbirdIp":"100.87.2.8/16","status":"Connected","fqdn":"mini.home.net","iceCandidateEndpoint":"8.8.8.8"},
            {"netbirdIp":"127.0.0.1","status":"Connected"},
            {"netbirdIp":"100.87.2.8","status":"Connected"},
            {"netbirdIp":"not an IP","status":"Connected"},
            {"netbirdIp":"224.0.0.1","status":"Connected"}
        ]}}"#;
        let r = parse(Source::NetBird, data);
        assert_eq!(r.len(), 2);
        assert_eq!(r[0].ip.to_string(), "100.87.2.8");
        assert_eq!(r[0].name, "mini");
        assert_eq!(r[0].source, Source::NetBird);
        assert!(r[0].online && !r[1].online);
        assert_eq!(r[1].ip.to_string(), "100.87.1.12");
        assert!(parse(Source::NetBird, b"{}").is_empty());
    }
    #[test]
    fn tailscale_includes_valid_ipv6_only_peer_and_ignores_untrusted_name_formatting() {
        let data=br#"{"BackendState":"Running","Self":{"TailscaleIPs":["100.83.1.2"]},"Peer":{
          "one":{"HostName":"work\u000a\u202e","Online":true,"TailscaleIPs":["100.83.1.3","fd7a::a"]},
          "two":{"DNSName":"desk.ts.net.","Online":false,"TailscaleIPs":["fd7a::b"]},
          "none":{"Online":true,"TailscaleIPs":["::","::1","100.83.1.2"]}
        }}"#;
        let r = parse(Source::Tailscale, data);
        assert_eq!(r.len(), 2);
        assert_eq!(r[0].ip.to_string(), "100.83.1.3");
        assert_eq!(r[0].name, "work");
        assert_eq!(r[1].ip.to_string(), "fd7a::b");
        assert_eq!(r[1].name, "desk");
        assert!(parse(Source::Tailscale, b"broken").is_empty());
    }
}

#[cfg(test)]
#[test]
#[ignore = "requires the local NetBird client"]
fn local_directory_count_only() {
    let raw = read_json(Source::NetBird).expect("installed client");
    let chosen = local_ip(Source::NetBird, &raw).expect("expected a VPN address");
    assert!(if_addrs::get_if_addrs()
        .unwrap()
        .iter()
        .any(|i| i.ip() == chosen));
    let peers = parse(Source::NetBird, &raw);
    println!(
        "NetBird inventory {} local peers, {} online",
        peers.len(),
        peers.iter().filter(|p| p.online).count()
    );
    assert!(!peers.is_empty());
}
