// Only loopback sockets and a local delay simulator. No interface inventory,
// installed VPN programs, credentials or public address service are used.
use super::*;
use crate::net::{self, Wire};

use std::net::{Ipv4Addr, SocketAddrV4};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::UdpSocket,
};

fn addr() -> SocketAddr {
    SocketAddr::from((Ipv4Addr::LOCALHOST, 0))
}
fn test_port() -> u16 {
    std::net::UdpSocket::bind(addr())
        .unwrap()
        .local_addr()
        .unwrap()
        .port()
}

struct Bridge {
    addr: SocketAddr,
    lost: Arc<AtomicBool>,
    data: Arc<AtomicUsize>,
    driver: tokio::task::JoinHandle<()>,
}
impl Drop for Bridge {
    fn drop(&mut self) {
        self.driver.abort()
    }
}
impl Bridge {
    async fn new(server: SocketAddr, delay: u64) -> Self {
        let sock = Arc::new(UdpSocket::bind(addr()).await.unwrap());
        let mut client = None;
        let bind = sock.local_addr().unwrap();
        let lost = Arc::new(AtomicBool::new(false));
        let data = Arc::new(AtomicUsize::new(0));
        let driver = tokio::spawn({
            let lost = lost.clone();
            let data = data.clone();
            async move {
                let mut buf = [0; 8192];
                loop {
                    let (n, src) = sock.recv_from(&mut buf).await.unwrap();
                    if lost.load(Relaxed) {
                        continue;
                    }
                    let to = if src == server {
                        let Some(c) = client else {
                            continue;
                        };
                        c
                    } else {
                        client = Some(src);
                        server
                    };
                    if !Proof::reserved(&buf[..n]) {
                        data.fetch_add(n, Relaxed);
                    }
                    if delay == 0 {
                        let _ = sock.send_to(&buf[..n], to).await;
                    } else {
                        let s = sock.clone();
                        let bytes = buf[..n].to_vec();
                        tokio::spawn(async move {
                            sleep(Duration::from_millis(delay)).await;
                            let _ = s.send_to(&bytes, to).await;
                        });
                    }
                }
            }
        });
        Self {
            addr: bind,
            lost,
            data,
            driver,
        }
    }
}

async fn handshake(host: bool, viewer: bool, delay: u64) -> (Wire, Wire, Bridge) {
    let port = test_port();
    let service = net::Listeners::listen(port, None, false, None, Some(addr().ip()), host).unwrap();
    let bridge = Bridge::new(SocketAddr::new(addr().ip(), port), delay).await;
    let server = async {
        let mut w = service.accept().await?;
        assert_eq!(w.rx.read_u8().await?, 7);
        w.tx.write_all(&[8]).await?;
        w.stop_listening();
        Ok::<_, anyhow::Error>(w)
    };
    let client = async {
        let mut w = net::dial_udp(bridge.addr, 0, viewer).await?;
        w.tx.write_all(&[7]).await?;
        assert_eq!(w.rx.read_u8().await?, 8);
        Ok::<_, anyhow::Error>(w)
    };
    let (a, b) = timeout(Duration::from_secs(6), async {
        tokio::try_join!(server, client)
    })
    .await
    .unwrap()
    .unwrap();
    assert!(a.indexed && b.indexed && a.compact && b.compact && a.displays && b.displays);
    assert_eq!(a.paths.is_some(), host && viewer);
    assert_eq!(b.paths.is_some(), host && viewer);
    (a, b, bridge)
}

pub(super) async fn port() -> Arc<dyn AsyncUdpSocket> {
    crate::udp::path(net::udp(addr()).unwrap()).await.unwrap()
}
fn table(wire: &Wire, host: bool, sock: Arc<dyn AsyncUdpSocket>, dest: SocketAddr) -> Arc<Table> {
    let holder = wire.paths.as_ref().unwrap();
    let mut t = Table::new(holder, wire.quic.as_ref().unwrap(), host, &[], &[]).unwrap();
    t.ports.push(sock);
    t.paths.push(Path::new(
        1,
        dest,
        Pair {
            local: 1,
            remote: 1,
        },
        1,
    ));
    let t = Arc::new(t);
    holder.install(Some(t.clone()));
    t
}
async fn payload(a: &mut Wire, b: &mut Wire, n: u8) {
    let video = vec![n; 90_432];
    let mut received = vec![0; video.len()];
    timeout(Duration::from_secs(3), async {
        a.tx.write_all(&video).await.unwrap();
        b.rx.read_exact(&mut received).await.unwrap();
        assert_eq!(received, video);
        b.tx.write_all(&[n]).await.unwrap();
        assert_eq!(a.rx.read_u8().await.unwrap(), n);
    })
    .await
    .expect("same ordered media and input streams must continue");
}
async fn settle(
    t: &Table,
    u: &Table,
    ca: &mut Clock,
    cb: &mut Clock,
    desired: u32,
) -> (Report, Report) {
    let mut last = (Report::default(), Report::default());
    for _ in 0..50 {
        last = (
            ca.tick(t, true, Instant::now()),
            cb.tick(u, false, Instant::now()),
        );
        if last.0.route == desired
            && last.1.route == desired
            && last.0.current > 0
            && last.1.current > 0
        {
            return last;
        }
        sleep(Duration::from_millis(70)).await;
    }
    panic!("target {desired}, reported {last:?}")
}

#[tokio::test]
async fn switches_real_quic_while_preserving_ordered_video_input_and_original_peer() {
    let (mut host, mut viewer, entry) = handshake(true, true, 10).await;
    let peer = host.peer;
    let server = port().await;
    let quicker = Bridge::new(server.local_addr().unwrap(), 0).await;
    let a = table(&host, true, server, quicker.addr);
    let b = table(&viewer, false, port().await, quicker.addr);
    payload(&mut host, &mut viewer, 1).await;
    assert_eq!(quicker.data.load(Relaxed), 0);
    let (mut ca, mut cb) = (Clock::default(), Clock::default());
    let first = settle(&a, &b, &mut ca, &mut cb, 1).await;
    assert_eq!(first.0.count, 2);
    assert!(first.0.origin > first.0.current);
    // Lose the original path completely. QUIC, including ACKs and input,
    // must be using the mutually verified addresses in both directions.
    entry.lost.store(true, Relaxed);
    payload(&mut host, &mut viewer, 2).await;
    assert!(quicker.data.load(Relaxed) >= 90_432);
    entry.lost.store(false, Relaxed);
    quicker.lost.store(true, Relaxed);
    let second = settle(&a, &b, &mut ca, &mut cb, 0).await;
    assert_eq!(second.0.changes, 2);
    assert_eq!(second.1.changes, 2);
    payload(&mut host, &mut viewer, 3).await;
    assert_eq!(host.peer, peer);
    assert!(host.quic.as_ref().unwrap().close_reason().is_none());
    println!("validated route {first:?}, after simulated LAN outage {second:?}");
}
#[tokio::test]
async fn older_peers_keep_their_wire_format_and_never_receive_path_probes() {
    for (h, v) in [(true, false), (false, true)] {
        let (mut a, mut b, _entry) = handshake(h, v, 0).await;
        payload(&mut a, &mut b, 4).await;
    }
}
#[tokio::test]
async fn encrypted_offer_is_length_limited_rejects_duplicates_and_has_no_port_negotiation_outside_luma(
) {
    use offer::{exchange, Offer, FIRST};
    let entry = Offer {
        kind: 1,
        addr: SocketAddrV4::new(Ipv4Addr::new(192, 168, 0, 25), FIRST),
    };
    let mut encoded = vec![];
    assert_eq!(
        exchange(&mut encoded, &mut &[0u8][..], &[entry], true)
            .await
            .unwrap(),
        (vec![], true)
    );
    let mut sink = vec![];
    assert_eq!(
        exchange(&mut sink, &mut encoded.as_slice(), &[], false)
            .await
            .unwrap(),
        (vec![entry], true)
    );
    for bytes in [
        &[99][..],
        &[1, 1, 192, 168, 0, 25, 0, 80],
        &[1, 1, 192],
        &[1, 8, 192, 168, 0, 25, 0, 1],
    ] {
        assert!(exchange(&mut sink, &mut &bytes[..], &[], false)
            .await
            .is_err());
    }
    let mut twice = vec![2];
    twice.extend_from_slice(&encoded[1..]);
    twice.extend_from_slice(&encoded[1..]);
    assert!(exchange(&mut sink, &mut twice.as_slice(), &[], false)
        .await
        .is_err());
}

#[tokio::test]
async fn authenticated_offers_switch_before_media_and_close_on_the_new_path() {
    let (mut h, mut v, entry) = handshake(true, true, 8).await;
    let (stats_a, stats_b) = (Metrics::default(), Metrics::default());
    let (sa, sb) = (
        Selection::new(h.paths.clone(), &stats_a),
        Selection::new(v.paths.clone(), &stats_b),
    );
    let (qa, qb) = (
        h.quic.as_ref().unwrap().clone(),
        v.quic.as_ref().unwrap().clone(),
    );
    let (a, b) = tokio::join!(
        offer::Inventory::loopback(2, true),
        offer::Inventory::loopback(3, false)
    );
    let socket_a = h.paths.clone().unwrap();
    let socket_b = v.paths.clone().unwrap();
    tokio::select! {
        r=sa.monitor(&socket_a,&qa,true,a)=>panic!("host stopped {r:?}"),
        r=sb.monitor(&socket_b,&qb,false,b)=>panic!("viewer stopped {r:?}"),
        _=sleep(Duration::from_secs(5))=>panic!("could not punch a direct path"),
        ()=async {
            tokio::join!(sa.ready.notified(), sb.ready.notified());
            for stats in [&stats_a,&stats_b] {
                // The faster direct path may be ready before the slow
                // rendezvous has collected all its own measurements.
                assert_eq!(stats.0.lock().unwrap().route,1);
                while stats.0.lock().unwrap().count<2 {
                    sleep(Duration::from_millis(20)).await;
                }
                let r=*stats.0.lock().unwrap();
                assert_eq!(r.route,1,"media must start on the LAN");
                assert_eq!(r.count,2,"the relay is last resort only");
                assert!(r.current>0 && r.origin>r.current,"{r:?}");
            }
            let before=entry.data.load(Relaxed);
            payload(&mut h,&mut v,57).await;
            assert_eq!(entry.data.load(Relaxed),before,"leaked QUIC to a known relay");
            entry.lost.store(true,Relaxed);
            payload(&mut v,&mut h,58).await;
        }=>{}
    }
    drop((sa, sb));
    drop(h);
    assert!(
        matches!(timeout(Duration::from_secs(2),qb.closed()).await.unwrap(),
        quinn::ConnectionError::ApplicationClosed(ref a) if a.error_code == 0u32.into())
    );
}

#[tokio::test]
async fn known_relay_with_no_authenticated_alternative_cannot_become_live() {
    let (h, v, entry) = handshake(true, true, 0).await;
    let (ha, va) = (Metrics::default(), Metrics::default());
    let sa = Selection::new(h.paths.clone(), &ha);
    let mut sb = Selection::new(v.paths.clone(), &va);
    sb.configure(true, None);
    let mut inventory = offer::Inventory::default();
    inventory.simulated.1 = true;
    tokio::select! {
        r=sa.monitor(h.paths.as_ref().unwrap(),h.quic.as_ref().unwrap(),true,inventory)=>panic!("{r:?}"),
        r=sb.run(v.quic.clone(),false)=>panic!("{r:?}"),
        _=sa.ready.notified()=>panic!("host accepted relay"),
        _=sb.ready.notified()=>panic!("viewer accepted relay"),
        ()=async {
            sleep(Duration::from_millis(960)).await;
            let before=entry.data.load(Relaxed);
            for stats in [&ha,&va] {
                let r=*stats.0.lock().unwrap();
                assert!(r.origin>0, "relay responds");
                assert_eq!(r.count,0);
                assert_eq!(r.current,0);
            }
            for side in [&h,&v] {
                let io=side.paths.as_ref().unwrap();
                socket::raw(io.as_ref(),side.peer,None,&[123;1200]).unwrap();
            }
            sleep(Duration::from_millis(90)).await;
            assert_eq!(entry.data.load(Relaxed),before);
        } => {}
    }
}

#[tokio::test]
async fn a_refresh_reuses_only_the_same_endpoint_on_the_same_socket() {
    let (h, _v, _entry) = handshake(true, true, 0).await;
    let server = h.paths.as_ref().unwrap();
    let conn = h.quic.as_ref().unwrap();
    let mut a = offer::Inventory::loopback(2, false).await.simulated.0;
    let mut b = offer::Inventory::loopback(3, false).await.simulated.0;
    let old = Table::new(server, conn, true, &a, &offer::describe(&b)).unwrap();
    assert_eq!(old.paths.len(), 2);
    old.active.store(1, Relaxed);
    let mut new = Table::new(server, conn, true, &a, &offer::describe(&b)).unwrap();
    assert!(new.retain(&old));
    assert!(Arc::ptr_eq(&old.paths[1].samples, &new.paths[1].samples));
    assert_eq!(new.active.load(Relaxed), 1);
    a[0].io = port().await;
    let mut new = Table::new(server, conn, true, &a, &offer::describe(&b)).unwrap();
    assert!(!new.retain(&old));
    assert!(!Arc::ptr_eq(&old.paths[1].samples, &new.paths[1].samples));
    // Pure pairing, never transmit to these example public addresses.
    a[0].mapped = Some(offer::Offer {
        kind: 4,
        addr: SocketAddrV4::new([1, 1, 1, 1].into(), 51234),
    });
    b[0].mapped = Some(offer::Offer {
        kind: 4,
        addr: SocketAddrV4::new([8, 8, 8, 8].into(), 53456),
    });
    let (links, back) = (
        offer::pairs(&a, &offer::describe(&b)),
        offer::pairs(&b, &offer::describe(&a)),
    );
    assert_eq!(links.len(), 2);
    assert_eq!(back.len(), 2);
    for (i, (l, r)) in links.iter().zip(back).enumerate() {
        assert_eq!(l.send, r.receive);
        assert_eq!(l.receive, r.send);
        assert_eq!(l.kind, if i == 0 { 1 } else { 3 });
        assert_eq!(l.kind, r.kind);
    }
}

async fn wait_both(a: &Metrics, b: &Metrics, kind: u32, changes: u32) {
    let mut stats = [Stats::default(); 2];
    for _ in 0..160 {
        a.add_to(&mut stats[0]);
        b.add_to(&mut stats[1]);
        if stats
            .iter()
            .all(|s| s.route == kind && s.switches >= changes && s.route_rtt_us > 0)
        {
            return;
        }
        sleep(Duration::from_millis(25)).await;
    }
    panic!(
        "expected {kind} after {changes} changes, got {:?}, {:?}",
        a.0.lock().unwrap(),
        b.0.lock().unwrap()
    );
}
#[tokio::test]
async fn tcp_last_resort_and_udp_return_preserve_the_same_streams() {
    failover(false).await;
}
#[tokio::test]
async fn one_warm_backup_only_carries_media_if_every_udp_path_has_failed() {
    failover(true).await;
}

#[tokio::test]
async fn silent_standby_is_replaced_before_udp_fails_without_restarting_the_session() {
    let (mut h, mut v, entry) = handshake(true, true, 0).await;
    let proxy = tokio::net::TcpListener::bind(entry.addr).await.unwrap();
    let listener = Arc::new(tokio::net::TcpListener::bind(addr()).await.unwrap());
    let destination = listener.local_addr().unwrap();
    let (ha, va) = (Metrics::default(), Metrics::default());
    let mut sa = Selection::new(h.paths.clone(), &ha);
    let sb = Selection::new(v.paths.clone(), &va);
    sa.configure(false, Some(listener.clone()));
    let cut = Notify::new();
    let forward = async {
        let connect = || async {
            let (a, _) = proxy.accept().await.unwrap();
            let b = tokio::net::TcpStream::connect(destination).await.unwrap();
            (a, b)
        };
        let (mut a, mut b) = connect().await;
        tokio::select! {
            _=cut.notified()=>{},
            r=tokio::io::copy_bidirectional(&mut a, &mut b)=>panic!("premature close {r:?}"),
        }
        // Leave the first socket pair open. Its NAT state vanished without a FIN.
        let (mut c, mut d) = connect().await;
        let _ = tokio::io::copy_bidirectional(&mut c, &mut d).await;
        drop((a, b));
    };
    let both_have = async |n| {
        while ha.0.lock().unwrap().count != n || va.0.lock().unwrap().count != n {
            sleep(Duration::from_millis(30)).await;
        }
    };
    tokio::select! {
        r=sa.run(h.quic.clone(),true)=>panic!("host stopped {r:?}"),
        r=sb.run(v.quic.clone(),false)=>panic!("viewer stopped {r:?}"),
        _=forward=>panic!("replacement closed early"),
        ()=async {
            tokio::join!(sa.ready.notified(),sb.ready.notified());
            both_have(2).await;
            payload(&mut h,&mut v,1).await;
            cut.notify_one();
            both_have(1).await;
            payload(&mut v,&mut h,2).await;
            both_have(2).await;
            for item in [&ha,&va] {
                let r = *item.0.lock().unwrap();
                assert_eq!((r.route,r.changes),(0,0));
            }
            entry.lost.store(true,Relaxed);
            wait_both(&ha,&va,4,1).await;
            payload(&mut h,&mut v,3).await;
        }=>{},
        _=sleep(Duration::from_secs(15))=>panic!("silent backup never recovered"),
    }
}

async fn failover(warm: bool) {
    let (mut h, mut v, entry) = handshake(true, true, 0).await;
    let listener = Arc::new(tokio::net::TcpListener::bind(entry.addr).await.unwrap());
    let (ha, va) = (Metrics::default(), Metrics::default());
    let mut sa = Selection::new(h.paths.clone(), &ha);
    let sb = Selection::new(v.paths.clone(), &va);
    sa.configure(false, Some(listener.clone()));
    tokio::select! {
        r=sa.run(h.quic.clone(),true)=>panic!("host stopped {r:?}"),
        r=sb.run(v.quic.clone(),false)=>panic!("viewer stopped {r:?}"),
        ()=async {
            tokio::join!(sa.ready.notified(),sb.ready.notified());
            wait_both(&ha,&va,0,0).await;
            payload(&mut h,&mut v,1).await;
            assert_eq!(ha.0.lock().unwrap().count,1);
            if warm {
                while ha.0.lock().unwrap().count<2 || va.0.lock().unwrap().count<2 {
                    sleep(Duration::from_millis(40)).await;
                }
                for item in [&ha,&va] {
                    let report=*item.0.lock().unwrap();
                    assert_eq!((report.route,report.changes),(0,0));
                }
                payload(&mut h,&mut v,7).await;
            }
            entry.lost.store(true,Relaxed);
            let lost=Instant::now();
            let (stall,selected)=tokio::join!(
                async {payload(&mut v,&mut h,2).await;lost.elapsed()},
                async {wait_both(&ha,&va,4,1).await;lost.elapsed()}
            );
            payload(&mut h,&mut v,3).await;
            let back=Instant::now();
            entry.lost.store(false,Relaxed);
            wait_both(&ha,&va,0,2).await;
            payload(&mut h,&mut v,4).await;
            println!("authenticated backup: warm={warm} selected in {selected:?}, in-flight stream resumed in {stall:?}, promoted back to UDP after {:?}",back.elapsed());
        }=>{},
        _=sleep(Duration::from_secs(11))=>panic!("automatic paths stalled"),
    }
    drop((sa, sb));
    assert_eq!(Arc::strong_count(&listener), 1);
}

#[tokio::test]
async fn tcp_first_can_still_upgrade_the_original_quic_to_direct_udp() {
    let port = test_port();
    let target = SocketAddr::new(addr().ip(), port);
    let serve =
        net::Listeners::open(port, None, false, None, Some(addr().ip()), net::Mode::Auto).unwrap();
    let mut h;
    let mut v;
    (h, v) = timeout(Duration::from_secs(5), async {
        let host = async {
            let mut wire = serve.accept().await.unwrap();
            assert_eq!(wire.rx.read_u8().await.unwrap(), 7);
            wire.tx.write_all(&[8]).await.unwrap();
            wire.stop_listening();
            wire
        };
        let view = async {
            let mut wire = net::dial_tls(target, 0, true).await.unwrap();
            wire.tx.write_all(&[7]).await.unwrap();
            assert_eq!(wire.rx.read_u8().await.unwrap(), 8);
            wire
        };
        tokio::join!(host, view)
    })
    .await
    .unwrap();
    assert_eq!(h.binding, v.binding);
    assert!(h.recovery_socket().is_none() && v.recovery_socket().is_none());
    let (ha, va) = (Metrics::default(), Metrics::default());
    let sa = Selection::new(h.paths.clone(), &ha);
    let sb = Selection::new(v.paths.clone(), &va);
    let (a, b) = tokio::join!(
        offer::Inventory::loopback(2, false),
        offer::Inventory::loopback(3, false)
    );
    let (qa, qb) = (h.quic.clone().unwrap(), v.quic.clone().unwrap());
    let (pa, pb) = (h.paths.clone().unwrap(), v.paths.clone().unwrap());
    assert!(pa.tcp_origin && pb.tcp_origin);
    payload(&mut h, &mut v, 9).await;
    tokio::select! {
        r=sa.monitor(&pa,&qa,true,a)=>panic!("host stopped {r:?}"),
        r=sb.monitor(&pb,&qb,false,b)=>panic!("viewer stopped {r:?}"),
        ()=async{
            tokio::join!(sa.ready.notified(), sb.ready.notified());
            wait_both(&ha,&va,1,1).await;
            assert_eq!(ha.0.lock().unwrap().count,2);
            payload(&mut v,&mut h,10).await;
        }=>{},
        _=sleep(Duration::from_secs(9))=>panic!("automatic UDP upgrade stalled"),
    }
}

#[tokio::test]
async fn both_peers_punch_before_an_in_memory_mapping_opens() {
    // The loopback gateway is the only real network. These representative
    // addresses are metadata for two in-memory packet queues.
    let x = SocketAddrV4::new([1, 1, 1, 1].into(), 49851);
    let y = SocketAddrV4::new([8, 8, 8, 8].into(), 49852);
    let (mut h, mut v, entry) = handshake(true, true, 0).await;
    let port = |local: SocketAddrV4, remote: SocketAddrV4| {
        let (device, nat) = tokio::io::duplex(96 * 1024);
        let (r, w) = tokio::io::split(device);
        let io = carrier::attach(local.into(), remote.into(), Box::new(r), Box::new(w));
        (offer::Inventory::mapped_fixture(local, io), nat)
    };
    let (a, mut one) = port(x, y);
    let (b, mut two) = port(y, x);
    let router = async {
        // Drop each first request. The router will not forward anything
        // until both endpoints have independently sent a reachability check.
        for socket in [&mut one, &mut two] {
            let length = socket.read_u16().await.unwrap();
            assert_eq!(length, 64);
            let mut frame = [0u8; 64];
            socket.read_exact(&mut frame).await.unwrap();
            assert!(Proof::reserved(&frame));
        }
        tokio::io::copy_bidirectional(&mut one, &mut two)
            .await
            .unwrap()
    };
    let (ha, va) = (Metrics::default(), Metrics::default());
    let sa = Selection::new(h.paths.clone(), &ha);
    let sb = Selection::new(v.paths.clone(), &va);
    let (qa, qb) = (h.quic.clone().unwrap(), v.quic.clone().unwrap());
    let (pa, pb) = (h.paths.clone().unwrap(), v.paths.clone().unwrap());
    tokio::select! {
        _=router=>panic!("simulated mapping closed"),
        r=sa.monitor(&pa,&qa,true,a)=>panic!("host stopped {r:?}"),
        r=sb.monitor(&pb,&qb,false,b)=>panic!("viewer stopped {r:?}"),
        ()=async{
            tokio::join!(sa.ready.notified(),sb.ready.notified());
            wait_both(&ha,&va,3,1).await;
            entry.lost.store(true,Relaxed);
            payload(&mut h,&mut v,59).await;
            payload(&mut v,&mut h,60).await;
        }=>{},
        _=sleep(Duration::from_secs(6))=>panic!("symmetric probing did not open the link"),
    }
}

// Run the two real probe clocks on simulated time. A port captures only
// probes sent by tick(); no test step manufactures quality or reachability.
#[derive(Debug, Default)]
struct ProbePort(Mutex<Option<Vec<u8>>>);
impl AsyncUdpSocket for ProbePort {
    fn try_send(&self, t: &quinn::udp::Transmit<'_>) -> std::io::Result<()> {
        assert!(Proof::reserved(t.contents));
        assert!(self
            .0
            .lock()
            .unwrap()
            .replace(t.contents.to_vec())
            .is_none());
        Ok(())
    }
    fn local_addr(&self) -> std::io::Result<SocketAddr> {
        Ok(addr())
    }
    fn create_io_poller(self: Arc<Self>) -> std::pin::Pin<Box<dyn quinn::UdpPoller>> {
        unreachable!()
    }
    fn poll_recv(
        &self,
        _: &mut std::task::Context<'_>,
        _: &mut [std::io::IoSliceMut<'_>],
        _: &mut [quinn::udp::RecvMeta],
    ) -> std::task::Poll<std::io::Result<usize>> {
        unreachable!()
    }
}

struct PeerClock {
    table: Table,
    clock: Clock,
    ports: Vec<Arc<ProbePort>>,
}
impl PeerClock {
    fn new(host: bool, kinds: &[u32]) -> Self {
        let ports: Vec<Arc<ProbePort>> = kinds.iter().map(|_| Arc::default()).collect();
        let paths = kinds
            .iter()
            .enumerate()
            .map(|(i, &kind)| {
                let peer = SocketAddr::from((
                    [127, 0, 0, if matches!(kind, 1 | 3) { 2 } else { 1 }],
                    49327 + i as u16,
                ));
                Path::new(
                    i,
                    peer,
                    Pair {
                        local: i as u8,
                        remote: i as u8,
                    },
                    kind,
                )
            })
            .collect();
        Self {
            table: Table {
                ports: ports
                    .iter()
                    .map(|p| p.clone() as Arc<dyn AsyncUdpSocket>)
                    .collect(),
                paths,
                origin_ip: None,
                forbid_relay: false,
                blocked: false.into(),
                proof: Proof::new(&[27; 32], host),
                active: 0.into(),
            },
            clock: Clock::default(),
            ports,
        }
    }
    fn answer(&self, other: &Self, index: usize, now: Instant, rtt: u64) -> Option<Vec<u8>> {
        let request = self.ports[index].0.lock().unwrap().take()?;
        if rtt == 0 {
            return None;
        }
        let mut buf = [0; LARGE];
        let remote = &other.table.paths[index];
        let response = remote
            .samples
            .lock()
            .unwrap()
            .incoming(
                &other.table.proof,
                remote.pair,
                &request,
                now + Duration::from_millis(rtt) / 2,
                other.table.selected(remote),
                &mut buf,
            )
            .unwrap();
        Some(response.to_vec())
    }
    fn deliver(&self, index: usize, arrived: Instant, response: Option<Vec<u8>>) {
        let Some(response) = response else {
            return;
        };
        let local = &self.table.paths[index];
        local.samples.lock().unwrap().incoming(
            &self.table.proof,
            local.pair,
            &response,
            arrived,
            false,
            &mut [0; LARGE],
        );
    }
    fn active(&self) -> usize {
        self.table.active.load(Relaxed)
    }
}

struct Link {
    host: PeerClock,
    viewer: PeerClock,
    now: Instant,
}
impl Link {
    fn new(kinds: &[u32]) -> Self {
        Self {
            host: PeerClock::new(true, kinds),
            viewer: PeerClock::new(false, kinds),
            now: Instant::now(),
        }
    }
    fn tick(&mut self, latency: &[u64]) {
        self.host.clock.tick(&self.host.table, true, self.now);
        self.viewer.clock.tick(&self.viewer.table, false, self.now);
        for (i, &rtt) in latency.iter().enumerate() {
            assert!(rtt < 45);
            let to_host = self.host.answer(&self.viewer, i, self.now, rtt);
            let to_viewer = self.viewer.answer(&self.host, i, self.now, rtt);
            let arrived = self.now + Duration::from_millis(rtt);
            self.host.deliver(i, arrived, to_host);
            self.viewer.deliver(i, arrived, to_viewer);
        }
        self.now += self.host.clock.delay().max(self.viewer.clock.delay());
    }
    fn play(&mut self, latency: &[u64], ms: u64) {
        let until = self.now + Duration::from_millis(ms);
        while self.now < until {
            self.tick(latency);
        }
    }
    fn routes(&self) -> (usize, usize) {
        (self.host.active(), self.viewer.active())
    }
    fn switches(&self) -> (u32, u32) {
        (self.host.clock.switches, self.viewer.clock.switches)
    }
}

#[test]
fn two_ports_of_one_overlay_do_not_oscillate_over_150_seconds() {
    let mut link = Link::new(&[0, 2]);
    link.play(&[10, 10], 1000);
    assert_eq!(link.routes(), (1, 1));
    let startup = link.switches();
    let until = link.now + Duration::from_secs(150);
    let mut n = 0u64;
    while link.now < until {
        let mut delays = [8 + (n * 3) % 5, 8 + (n * 2 + 1) % 5];
        if let Some(burst) = [20, 32, 40, 26].get((n % 23) as usize) {
            delays[link.host.active()] = *burst;
        }
        link.tick(&delays);
        n += 1;
    }
    println!(
        "two UDP ports, 150 s of simulated jitter: {startup:?} -> {:?}",
        link.switches()
    );
    assert_eq!(link.switches(), startup);
    assert_eq!(link.routes(), (1, 1));
}

#[test]
fn a_genuinely_faster_route_can_win_then_survive_a_change_of_lead() {
    for path in [1, 3] {
        // LAN and public UDP
        let mut link = Link::new(&[0, 2, path]);
        link.play(&[11, 10, 28], 1000);
        assert_eq!(link.routes(), (1, 1));
        link.play(&[11, 10, 1], 2800);
        assert_eq!(
            link.routes(),
            (2, 2),
            "a much faster path {path} cannot wait for a blanket cooldown"
        );
        link.play(&[10, 9, 38], 200);
        assert_eq!(link.routes(), (2, 2));
        link.play(&[10, 9, 38], 3600);
        assert_eq!(link.routes(), (1, 1));
    }
}

#[test]
fn a_failed_port_and_return_of_direct_udp_bypass_election_delays() {
    let mut link = Link::new(&[0, 2, 4]);
    link.play(&[10, 9, 1], 1000);
    assert_eq!(link.routes(), (1, 1));
    link.play(&[10, 0, 1], 400);
    assert_eq!(link.routes(), (0, 0));
    link.play(&[0, 0, 1], 600);
    assert_eq!(link.routes(), (2, 2));
    link.play(&[13, 0, 1], 1000);
    assert_eq!(link.routes(), (0, 0));
    link.play(&[13, 13, 1], 12_000);
    assert_eq!(
        link.routes(),
        (0, 0),
        "the startup tie-break must not run twice"
    );
    assert_eq!(link.switches(), (4, 4));
}

#[test]
fn an_overlay_with_a_sustained_lead_can_still_win() {
    let mut link = Link::new(&[0, 2]);
    link.play(&[10, 10], 5000);
    assert_eq!(link.routes(), (1, 1));
    link.play(&[10, 30], 1200);
    assert_eq!(link.routes(), (1, 1));
    link.play(&[10, 30], 1800);
    assert_eq!(link.routes(), (0, 0));
    link.play(&[10, 10], 8000);
    assert_eq!(link.switches(), (2, 2));
}

#[test]
fn a_relay_yields_to_any_direct_route_after_an_outage() {
    let mut link = Link::new(&[5, 3]);
    link.play(&[1, 25], 1000);
    assert_eq!(link.routes(), (1, 1));
    link.play(&[1, 0], 500);
    assert_eq!(link.routes(), (0, 0));
    link.play(&[1, 25], 1300);
    assert_eq!(link.routes(), (1, 1));
    link.play(&[0, 0], 1500);
    link.play(&[0, 25], 2300);
    assert_eq!(link.routes(), (1, 1));
}
