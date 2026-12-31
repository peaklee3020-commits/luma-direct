//! Exercise the actual packet reader and writer without native keyboard,
//! desktop, or codec APIs. All network traffic stays on loopback.
use super::*;

const CFG: Config = Config {
    platform: 1,
    max_edge: 1920,
    fps: 60,
    mbps: 20,
    codec: 1,
    flags: TCP_ONLY,
};

#[tokio::test]
async fn only_observed_opening_progress_can_extend_a_packet_deadline() {
    let r = Rate::default();
    let normal = Duration::from_millis(2);
    let pending = std::future::pending::<()>;
    assert!(r.packet_timeout(normal, true, pending()).await.is_err());
    r.frame_progress(1, 65536, 1024 * 1024);
    assert!(r.packet_timeout(normal, false, pending()).await.is_err());
    let (tx, rx) = tokio::sync::oneshot::channel();
    let io = r.packet_timeout(normal, true, async {
        r.frame_progress(1, 131072, 1024 * 1024);
        rx.await
    });
    tokio::pin!(io);
    assert!(timeout(Duration::from_millis(20), &mut io).await.is_err());
    tx.send(123).unwrap();
    assert_eq!(io.await.unwrap().unwrap(), 123);
    assert_eq!(r.acked.load(Relaxed), 0);
}

#[tokio::test]
async fn a_large_repaint_waits_for_its_own_ack_but_a_small_patch_can_pipeline() {
    let cfg = Config {
        max_edge: 3840,
        flags: TCP_ONLY | SHARP,
        ..CFG
    };
    let (h, mut ch) = Session::new(true, cfg);
    h.active.store(true, Relaxed);
    h.modern.store(true, Relaxed);
    h.still.set_compact(true);
    h.still.rgb.set_indexed(true);
    h.rate.limit.store(11, Relaxed);
    assert!(h.video(&[1; 32], 3840, 2160, crate::desktop::RGB_FIRST, true));
    ch.video.try_recv().unwrap();
    h.rate.acked.store(1, Relaxed);
    let mut data = vec![0; 280 * 1024];
    data[4] = 0x88;
    assert!(h.video(&data[..4096], 3840, 2160, crate::desktop::RGB, false));
    ch.video.try_recv().unwrap();
    assert_ne!(h.wants(), 0);
    assert!(h.video(&data, 3840, 2160, crate::desktop::RGB, false));
    ch.video.try_recv().unwrap();
    assert_eq!(h.wants(), 0);
    for (seq, blocked) in [(2, true), (3, false)] {
        let bytes = [small(ACK, seq), small(GOODBYE, 0)].concat();
        let mut reader: net::Reader = Box::new(std::io::Cursor::new(bytes));
        h.read_loop(&mut reader, cfg, Instant::now()).await.unwrap();
        assert_eq!(h.wants() == 0, blocked);
    }
}

#[tokio::test]
async fn first_picture_progress_cannot_grant_an_extra_frame_or_survive_its_ack() {
    let cfg = Config {
        max_edge: 3840,
        flags: TCP_ONLY | SHARP,
        ..CFG
    };
    let size = 1024 * 1024;
    let step = PROGRESS_STEP as u32;
    for (modern, notes, valid, percent) in [
        (true, vec![step, step * 2], true, 12),
        (true, vec![0], false, 0),
        (true, vec![step, step], false, 6),
        (true, vec![step, step + 1], false, 6),
        (true, vec![size], false, 0),
        (true, vec![size + 1], false, 0),
        (false, vec![step], false, 0),
    ] {
        let (h, _ch) = Session::new(true, cfg);
        h.active.store(true, Relaxed);
        h.modern.store(true, Relaxed);
        h.still.set_compact(true);
        h.still.rgb.set_indexed(modern);
        h.rate.limit.store(4, Relaxed);
        if modern {
            assert!(h.video(
                &vec![1; size as usize],
                3840,
                2160,
                crate::desktop::RGB_FIRST,
                true
            ));
            assert_eq!(h.wants(), 0);
        }
        let mut bytes = Vec::new();
        for n in notes {
            bytes.extend(frame_progress(1, n));
        }
        bytes.extend(small(GOODBYE, 0));
        let mut reader: net::Reader = Box::new(std::io::Cursor::new(bytes));
        assert_eq!(
            h.read_loop(&mut reader, cfg, Instant::now()).await.is_ok(),
            valid
        );
        assert_eq!(h.stats().first_percent, percent);
        assert_eq!(h.rate.acked.load(Relaxed), 0);
        if valid {
            assert_eq!(h.wants(), 0);
            let bytes = [small(ACK, 1), frame_progress(1, step * 3)].concat();
            let mut reader: net::Reader = Box::new(std::io::Cursor::new(bytes));
            assert!(h.read_loop(&mut reader, cfg, Instant::now()).await.is_err());
            assert_eq!(h.stats().first_percent, 0);
            assert_ne!(h.wants(), 0);
        }
    }
}

#[tokio::test]
async fn high_rate_video_can_pipeline_multiple_large_nonkey_frames() {
    let (h, mut ch) = Session::new(
        true,
        Config {
            max_edge: 3840,
            mbps: 100,
            ..CFG
        },
    );
    h.active.store(true, Relaxed);
    h.modern.store(true, Relaxed);
    h.still.set_compact(true);
    h.still.rgb.set_indexed(true);
    h.rate.limit.store(9, Relaxed);
    h.rate.target.store(100000, Relaxed);
    let mut bytes = vec![20; 300 * 1024];
    bytes[..4].copy_from_slice(&[0, 0, 0, 1]);
    assert!(h.video(&bytes, 3840, 2160, 1, true));
    ch.video.try_recv().unwrap();
    assert_eq!(h.wants(), 0);
    h.rate.acked.store(1, Relaxed);
    h.wants();
    for _ in 0..3 {
        assert!(h.video(&bytes, 3840, 2160, 1, false));
        ch.video.try_recv().unwrap();
        assert_ne!(h.wants(), 0);
    }
    h.rate.target.store(2_000, Relaxed);
    assert_eq!(h.wants(), 0);
}

#[tokio::test]
async fn video_progress_is_tied_to_the_current_unacked_frame() {
    let cfg = Config {
        max_edge: 3840,
        ..CFG
    };
    let size = 480 * 1024;
    let step = PROGRESS_STEP as u32;
    for (seq, end, ok) in [
        (2, step * 2, true),
        (2, step, false),
        (1, step * 2, false),
        (3, step * 2, false),
        (2, size, false),
    ] {
        let (h, mut ch) = Session::new(true, cfg);
        h.active.store(true, Relaxed);
        h.modern.store(true, Relaxed);
        h.still.set_compact(true);
        h.still.rgb.set_indexed(true);
        h.rate.limit.store(10, Relaxed);
        assert!(h.video(&[0, 0, 1, 5], 3840, 2160, 1, true));
        ch.video.try_recv().unwrap();
        let mut data = vec![12; size as usize];
        data[..4].copy_from_slice(&[0, 0, 0, 1]);
        assert!(h.video(&data, 3840, 2160, 1, true));
        let bytes = [
            small(ACK, 1),
            frame_progress(2, step),
            frame_progress(seq, end),
            small(GOODBYE, 0),
        ]
        .concat();
        let mut reader: net::Reader = Box::new(std::io::Cursor::new(bytes));
        assert_eq!(
            h.read_loop(&mut reader, cfg, Instant::now()).await.is_ok(),
            ok
        );
        assert_eq!(h.rate.acked.load(Relaxed), 1);
        assert_eq!(h.stats().first_percent, 0);
        assert_eq!(h.wants(), 0);
    }
}

#[tokio::test]
async fn full_input_queue_keeps_the_last_move_before_a_click() {
    let (h, _ch) = Session::new(true, CFG);
    h.modern.store(true, Relaxed);
    let filler = Input {
        kind: 2,
        x: 1,
        y: 2,
    };
    while h.media_tx.try_send(Media::Input(filler)).is_ok() {}
    let position = Input {
        kind: MOVE,
        x: 49600,
        y: 15432,
    };
    let press = Input {
        kind: 3,
        x: 1,
        y: 1,
    };
    let release = Input { y: 0, ..press };
    let bytes = [
        position.encode(1),
        press.encode(2),
        release.encode(3),
        small(GOODBYE, 0),
    ]
    .concat();
    let mut reader: net::Reader = Box::new(std::io::Cursor::new(bytes));
    let read = h.read_loop(&mut reader, CFG, Instant::now());
    tokio::pin!(read);
    tokio::select! {
        biased;
        r=&mut read => panic!("input skipped a full queue: {r:?}"),
        _=tokio::task::yield_now()=>{}
    }
    assert_eq!(h.accepted.load(Relaxed), 0, "unapplied movement was ACKed");
    h.media.lock().unwrap().try_iter().for_each(drop);
    h.space.notify_one();
    read.await.unwrap();
    let applied: Vec<_> = h
        .media
        .lock()
        .unwrap()
        .try_iter()
        .map(|m| match m {
            Media::Input(i) => i,
            _ => panic!(),
        })
        .collect();
    assert_eq!(applied, [position, press, release]);
    assert_eq!(h.accepted.load(Relaxed), 3);
}

#[tokio::test]
async fn a_cold_decoder_holds_its_credit_but_answers_ping_and_goodbye() {
    let (v, mut ch) = Session::new(false, CFG);
    v.modern.store(true, Relaxed);
    let key = Frame::encode(&[0, 0, 1, 0x65], 1280, 720, 1, true, 1);
    let bytes = [key, small(PING, 85), small(GOODBYE, 0)].concat();
    let mut reader: net::Reader = Box::new(std::io::Cursor::new(bytes));
    timeout(
        Duration::from_millis(150),
        v.read_loop(&mut reader, CFG, Instant::now()),
    )
    .await
    .expect("decoder stopped the heartbeat reader")
    .unwrap();
    assert_eq!(ch.ctrl.try_recv().unwrap(), small(PONG, 85));
    assert!(ch.ctrl.try_recv().is_err());
    assert!(matches!(
        v.media.lock().unwrap().try_recv(),
        Ok(Media::Video(_))
    ));
    v.video_consumed();
    assert_eq!(ch.ctrl.try_recv().unwrap(), small(ACK, 1));
}

#[tokio::test]
async fn stalled_decoder_retries_a_keyframe_before_reporting_a_local_error() {
    let (v, mut ch) = Session::new(false, CFG);
    v.active.store(true, Relaxed);
    v.reserve_credit(1).unwrap();
    v.video_consumed();
    assert_eq!(ch.ctrl.try_recv().unwrap(), small(ACK, 1));
    v.reserve_credit(2).unwrap();
    let monitor = v.meter(CFG, None);
    tokio::pin!(monitor);
    tokio::select! {
        _=&mut monitor => panic!("no recovery attempt"),
        b=ch.ctrl.recv()=>assert_eq!(b.unwrap(), small(RESYNC,0)),
        _=sleep(Duration::from_secs(5))=>panic!("stalled decoder was ignored")
    }
    let error = timeout(Duration::from_secs(7), monitor)
        .await
        .unwrap()
        .unwrap_err();
    assert!(error.to_string().contains("解码"));
    assert!(!error.is::<tokio::time::error::Elapsed>());
}

#[test]
fn decoder_timer_ignores_static_desktops_and_resets_on_progress() {
    let (v, mut ch) = Session::new(false, CFG);
    v.active.store(true, Relaxed);
    let mut watch = DecoderWatch::default();
    let start = Instant::now();
    let tick = |watch: &mut DecoderWatch, seconds| {
        watch
            .tick(&v, start + Duration::from_secs(seconds))
            .unwrap();
    };
    tick(&mut watch, 0);
    tick(&mut watch, 3600);
    assert!(ch.ctrl.try_recv().is_err());
    v.reserve_credit(1).unwrap();
    tick(&mut watch, 3601);
    tick(&mut watch, 3604);
    assert_eq!(ch.ctrl.try_recv().unwrap(), small(RESYNC, 0));
    tick(&mut watch, 3607);
    assert!(ch.ctrl.try_recv().is_err(), "repeated keyframe requests");
    v.reserve_credit(2).unwrap();
    v.video_consumed();
    assert_eq!(ch.ctrl.try_recv().unwrap(), small(ACK, 1));
    tick(&mut watch, 3609);
    v.video_consumed();
    assert_eq!(ch.ctrl.try_recv().unwrap(), small(ACK, 2));
    tick(&mut watch, 7200);
    assert!(ch.ctrl.try_recv().is_err());
}

#[test]
fn cold_start_failure_is_distinct_from_repeated_network_loss() {
    let (v, mut ch) = Session::new(false, CFG);
    v.active.store(true, Relaxed);
    v.modern.store(true, Relaxed);
    v.reserve_credit(1).unwrap();
    let start = Instant::now();
    let mut watch = DecoderWatch::default();
    watch.tick(&v, start).unwrap();
    watch.tick(&v, start + Duration::from_secs(3)).unwrap();
    assert_eq!(ch.ctrl.try_recv().unwrap(), small(RESYNC, 0));
    let err = watch.tick(&v, start + Duration::from_secs(8)).unwrap_err();
    assert!(err.to_string().contains("启动"));
    assert!(!err.is::<resume::Interrupted>());
}

async fn local_wires() -> (Wire, Wire) {
    let p = port();
    let address = SocketAddr::from(([127, 0, 0, 1], p));
    let listener = net::Listeners::with_socket(p, None, true, None, Some(address.ip())).unwrap();
    tokio::try_join!(listener.accept(), net::connect_tcp(address, 0)).unwrap()
}

#[tokio::test]
async fn legacy_transport_loss_does_not_trigger_an_unsupported_rejoin() {
    let (v, ch) = Session::new(false, CFG);
    let (_host, mut wire) = timeout(Duration::from_secs(2), local_wires())
        .await
        .unwrap();
    wire.session_secret = None;
    wire.rx = Box::new(tokio::io::empty());
    let result = timeout(
        Duration::from_millis(500),
        v.supervise(wire, ch, CFG, "127.0.0.1", 0),
    )
    .await
    .unwrap();
    assert!(result.is_err());
    assert_eq!(v.stats().recovering, 0);
    assert_eq!(v.stats().attempt, 0);
    assert!(v
        .events
        .lock()
        .unwrap()
        .try_iter()
        .all(|e| e.kind != RECONNECTING));
}

async fn stop_during_video(drain: bool) {
    let (h, ch) = Session::new(true, CFG);
    let (mut wire, _client) = local_wires().await;
    // A small pipe guarantees that cancellation occurs inside a packet.
    let (tx, mut rx) = tokio::io::duplex(32);
    wire.tx = Box::new(tx);
    let host = h.supervise(wire, ch, CFG, "127.0.0.1", 0);
    let client = async {
        event(&h, LIVE).await;
        let mut data = [0x65; 512];
        data[..4].copy_from_slice(&[0, 0, 0, 1]);
        assert!(h.video(&data, 1280, 720, 1, true));
        loop {
            let tag = rx.read_u8().await.unwrap();
            let n = rx.read_u32().await.unwrap() as usize;
            if tag == VIDEO {
                h.cancel.notify_one();
                if drain {
                    let mut payload = vec![0; n];
                    rx.read_exact(&mut payload)
                        .await
                        .expect("frame was truncated by Stop");
                    assert_eq!(&payload[META..], data);
                    assert_eq!(read(&mut rx, false).await.unwrap().0, GOODBYE);
                }
                break;
            }
            assert_eq!(tag, PING);
            assert_eq!(n, 4);
            rx.read_u32().await.unwrap();
        }
    };
    let (r, ()) = tokio::join!(host, client);
    r.unwrap();
}

#[tokio::test]
async fn stop_finishes_an_inflight_frame_before_sending_goodbye() {
    timeout(Duration::from_secs(2), stop_during_video(true))
        .await
        .unwrap();
}

#[tokio::test]
async fn stop_never_waits_for_a_blocked_peer_indefinitely() {
    timeout(Duration::from_secs(2), stop_during_video(false))
        .await
        .unwrap();
}

#[tokio::test]
async fn tcp_stop_drains_late_packets_without_applying_them() {
    let (host, ch) = Session::new(true, CFG);
    let (mut wire, _client) = local_wires().await;
    let (socket, mut remote) = tokio::io::duplex(32);
    let (rx, tx) = tokio::io::split(socket);
    wire.tx = Box::new(tx);
    wire.rx = Box::new(rx);
    let service = host.supervise(wire, ch, CFG, "127.0.0.1", 0);
    let peer = async {
        event(&host, LIVE).await;
        host.cancel.notify_one();
        loop {
            let (kind, _) = read(&mut remote, false).await.unwrap();
            if kind == GOODBYE {
                break;
            }
            assert_eq!(kind, PING);
        }
        assert_eq!(remote.read(&mut [0u8; 1]).await.unwrap(), 0);
        // A peer can be writing while the close message is still in flight.
        // More than the duplex capacity proves that the read half is drained.
        let button = Input {
            kind: 3,
            x: 1,
            y: 1,
        }
        .encode(1);
        for _ in 0..8 {
            remote.write_all(&button).await.unwrap();
        }
        remote.shutdown().await.unwrap();
    };
    let (stopped, ()) = timeout(Duration::from_secs(1), async {
        tokio::join!(service, peer)
    })
    .await
    .unwrap();
    stopped.unwrap();
    assert!(host.media.lock().unwrap().try_recv().is_err());
    assert_eq!(host.accepted.load(Relaxed), 0);
}

async fn rotating_pin_survives_rejoin(flags: u32) {
    // The host is fully local and stores no real credentials. A short code
    // lifetime is the sole change to the normal unattended handshake.
    const INITIAL: &str = "79263415";
    let lifetime = Duration::from_millis(800);
    let cfg = Config { flags, ..CFG };
    let expected = if flags & TCP_ONLY != 0 { 2 } else { 1 };
    let p = port();
    let mut q = port();
    while q == p {
        q = port();
    }
    let target = SocketAddr::from(([127, 0, 0, 1], p));
    let (mut h, hc) = Session::new(true, cfg);
    let setup = Arc::get_mut(&mut h).unwrap();
    setup.bind_ip = Some(target.ip());
    setup
        .policy
        .vault
        .configure_personal("test-only personal fixture")
        .unwrap();
    let (v, vc) = Session::new(false, Config { platform: 2, ..cfg });
    let serve = h.host_pair_for("", p, INITIAL, lifetime);
    let join = async {
        event(&h, READY).await;
        let renewed = event(&h, NEW_PIN).await.text;
        assert_ne!(renewed, INITIAL);
        let (old, _) = Session::new(false, v.config);
        assert!(
            old.client_pair(target, 0, INITIAL).await.is_err(),
            "expired code established a new session"
        );
        assert!(event(&h, INFO).await.text.contains("验证失败"));
        // Use a fresh full lifetime even on a busy CI machine.
        let current = event(&h, NEW_PIN).await.text;
        assert_ne!(current, renewed);
        v.client_pair(target, q, &current).await.unwrap()
    };
    let (server, (mut client, options)) = tokio::join!(serve, join);
    let (wire, settings) = server.unwrap();
    // Simulate one socket losing its read side. Pairing, all protocol
    // packets, and redial go through the real loopback transports.
    let (mut pipe, rx) = tokio::io::duplex(32768);
    let mut source = std::mem::replace(&mut client.rx, Box::new(rx));
    let cut = Notify::new();
    let relay = async {
        tokio::select! {
            _=cut.notified()=>{},
            result=tokio::io::copy(&mut source, &mut pipe)=>panic!("connection closed early: {result:?}"),
        }
        drop(pipe);
        drop(source);
    };
    let addr = target.to_string();
    let host = h.supervise(wire, hc, settings, "", p);
    let viewer = v.supervise(client, vc, options, &addr, q);
    let check = async {
        tokio::join!(event(&h, LIVE), event(&v, LIVE));
        sleep(lifetime + Duration::from_millis(150)).await;
        assert!(
            h.events.lock().unwrap().try_recv().is_err(),
            "the live session renewed its login code"
        );
        for cycle in 0..=1 {
            assert_eq!(h.stats().transport, expected);
            assert_eq!(v.stats().transport, expected);
            assert_eq!(h.stats().rejoins, cycle);
            assert_eq!(v.stats().rejoins, cycle);
            assert_eq!(h.wants(), 2);
            let data = [0, 0, 1, 0x65, cycle as u8];
            assert!(h.video(&data, 640, 360, 1, true));
            loop {
                if let Ok(Media::Video(frame)) = v.media.lock().unwrap().try_recv() {
                    assert_eq!(frame.data.as_ref(), data);
                    v.space.notify_one();
                    v.video_consumed();
                    break;
                }
                sleep(Duration::from_millis(3)).await;
            }
            if cycle == 0 {
                cut.notify_one();
                tokio::join!(event(&h, RECONNECTING), event(&v, RECONNECTING));
                assert!(!h.prepare_rebind());
                tokio::join!(event(&h, RESUMED), event(&v, RESUMED));
                assert!(!h.prepare_rebind());
            }
        }
        if expected == 1 {
            h.cancel.notify_one();
        } else {
            v.cancel.notify_one();
        }
    };
    let (host_result, viewer_result, (), ()) = tokio::join!(host, viewer, relay, check);
    host_result.unwrap();
    viewer_result.unwrap();
    for peer in [&h, &v] {
        assert!(peer
            .events
            .lock()
            .unwrap()
            .try_iter()
            .all(|e| !matches!(e.kind, RECONNECTING | NEW_PIN | APPROVE)));
    }
}

#[tokio::test]
async fn tcp_renews_waiting_pin_and_recovers_without_relogin() {
    timeout(
        Duration::from_secs(12),
        rotating_pin_survives_rejoin(TCP_ONLY),
    )
    .await
    .expect("TCP session stalled or retried after Stop");
}

#[tokio::test]
async fn quic_renews_waiting_pin_and_recovers_without_relogin() {
    timeout(Duration::from_secs(12), rotating_pin_survives_rejoin(0))
        .await
        .expect("QUIC session stalled or retried after Stop");
}

async fn restore_udp(host_flags: u32, viewer_flags: u32, expected: u32) {
    // Reserving the loopback UDP port forces the first handshake onto
    // TCP even when both ends would prefer QUIC. Release it before redial.
    let holder = reserve_loopback();
    let target = holder.local_addr().unwrap();
    let p = target.port();
    let q = port();
    let (mut h, hc) = Session::new(
        true,
        Config {
            flags: host_flags,
            ..CFG
        },
    );
    let setup = Arc::get_mut(&mut h).unwrap();
    setup.bind_ip = Some(target.ip());
    setup
        .policy
        .vault
        .configure_personal("test-only personal fixture")
        .unwrap();
    let (v, vc) = Session::new(
        false,
        Config {
            platform: 2,
            flags: viewer_flags | SHARP,
            ..CFG
        },
    );
    let login = async {
        event(&h, READY).await;
        v.client_pair(target, q, "79263415").await
    };
    // A bind failure must report its original error instead of waiting
    // for an impossible READY event until the outer timeout.
    let ((mut wire, settings), (client, options)) =
        tokio::try_join!(h.host_pair("", p, "79263415"), login).unwrap();
    assert!(wire.quic.is_none() && client.quic.is_none());
    for negotiated in [settings, options] {
        assert_eq!(negotiated.flags & TCP_ONLY != 0, expected == 2);
    }
    drop(holder);
    let (cut, socket) = tokio::io::duplex(256);
    wire.rx = Box::new(socket);
    let addr = target.to_string();
    let check = async {
        let capture = event(&h, LIVE).await.config;
        event(&v, LIVE).await;
        assert_eq!(h.stats().transport, 2);
        assert!(!h.sharp(), "1080p TCP must retain the compatibility path");
        drop(cut);
        tokio::join!(event(&h, RESUMED), event(&v, RESUMED));
        assert_eq!(
            (h.stats().transport, v.stats().transport),
            (expected, expected)
        );
        assert_eq!(h.sharp(), expected == 1);
        // The native host chooses its capture pixel format only at LIVE.
        assert_eq!(capture.flags & SHARP != 0, expected == 1);
        v.cancel.notify_one();
    };
    let (hr, vr, ()) = tokio::join!(
        h.supervise(wire, hc, settings, "", p),
        v.supervise(client, vc, options, &addr, q),
        check
    );
    hr.unwrap();
    vr.unwrap();
}

#[tokio::test]
async fn udp_recovery_retries_when_a_temporary_tcp_fallback_ends() {
    timeout(Duration::from_secs(12), restore_udp(0, 0, 1))
        .await
        .unwrap();
}

#[tokio::test]
async fn udp_recovery_honors_tcp_only_on_either_end() {
    timeout(Duration::from_secs(12), async {
        tokio::join!(restore_udp(TCP_ONLY, 0, 2), restore_udp(0, TCP_ONLY, 2));
    })
    .await
    .unwrap();
}

// Switch two equal-sized synthetic screens while the video transport drops.
// Only the loopback TLS pair is real. The native capture and decoder roles
// are replaced by an IDR marker and an explicit lease completion.
#[tokio::test]
async fn display_change_in_progress_survives_a_temporary_disconnect() {
    use crate::session::displays::{Display, DisplayList};
    fn list(active: u32) -> DisplayList {
        let mut screens = DisplayList {
            count: 2,
            active,
            ..Default::default()
        };
        screens.displays[0] = Display {
            id: 1,
            width: 1280,
            height: 720,
            flags: 1,
        };
        screens.displays[1] = Display {
            id: 2,
            width: 1280,
            height: 720,
            flags: 2,
        };
        screens
    }
    async fn accept_key(v: &Session, revision: u32) {
        loop {
            if let Ok(Media::DisplayKey(r, frame)) = v.media.lock().unwrap().try_recv() {
                assert_eq!(r, revision);
                assert!(v.enter_display(r));
                assert_eq!(frame.data[4], revision as u8);
                assert_eq!(v.displays(), list(revision));
                v.space.notify_one();
                v.video_consumed();
                return;
            }
            sleep(Duration::from_millis(2)).await;
        }
    }
    timeout(Duration::from_secs(8),async{
        let (mut h,hc)=Session::new(true,CFG);
        Arc::get_mut(&mut h).unwrap().bind_ip=Some(std::net::Ipv4Addr::LOCALHOST.into());
        let (v,vc)=Session::new(false,Config{platform:2,..CFG});
        let (incoming,mut outgoing)=local_wires().await;
        let (mut pipe,rx)=tokio::io::duplex(32768);
        let mut source=std::mem::replace(&mut outgoing.rx,Box::new(rx));
        let cut=Notify::new();
        let relay=async {
            tokio::select!{
                _=cut.notified()=>{},
                result=tokio::io::copy(&mut source,&mut pipe)=>panic!("connection closed early: {result:?}"),
            }
            drop(pipe);
            drop(source);
        };
        let p=port();
        let target=format!("127.0.0.1:{p}");
        let host=h.supervise(incoming,hc,v.config,"",p);
        let viewer=v.supervise(outgoing,vc,h.config,&target,0);
        let exercise=async {
            tokio::join!(event(&h,LIVE),event(&v,LIVE));
            assert!(h.publish_displays(list(1)));
            assert!(h.video(&[0,0,1,0x65,1],1280,720,1,true));
            accept_key(&v,1).await;
            assert!(v.select_display(2));
            while h.take_display()==0 {sleep(Duration::from_millis(2)).await;}
            cut.notify_one();
            tokio::join!(event(&h,RECONNECTING),event(&v,RECONNECTING));
            tokio::join!(event(&h,RESUMED),event(&v,RESUMED));
            assert_eq!(h.wants(),0);
            assert!(v.awaiting_display(), "resumption unblocked the client before the active switch completed");
            assert!(h.publish_displays(list(2)));
            assert_eq!(h.wants(),2);
            assert!(h.video(&[0,0,1,0x65,2],1280,720,1,true));
            accept_key(&v,2).await;
            while h.awaiting_display(){sleep(Duration::from_millis(2)).await;}
            assert_eq!(h.stats().rejoins,1);
            assert_eq!(v.stats().rejoins,1);
            v.cancel.notify_one();
        };
        let (a,b,(),())=tokio::join!(host,viewer,exercise,relay);
        a.unwrap();b.unwrap();
    }).await.expect("screen switch stalled during redial");
}

async fn verify_uhd_rgb_and_click(host: &Session, viewer: &Session) {
    let (w, height) = (3840u32, 2160u32);
    let mut bgra = vec![0u8; (w * height * 4) as usize];
    // Incompressible prefix spanning multiple TCP chunks; the rest of
    // the UHD page is a flat desktop with one changing pixel.
    let mut seed = 294807u32;
    for b in bgra.iter_mut().take(96_000) {
        seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
        *b = (seed >> 24) as u8;
    }
    let click = Input {
        kind: 3,
        x: 1,
        y: 1,
    };
    let release = Input { y: 0, ..click };
    let mut inputs = Vec::new();
    let mut submitted = false;
    let mut samples = 0;
    loop {
        if !submitted && host.wants() != 0 {
            bgra[100_001] ^= 1;
            submitted = host.rgb(w, height, w as usize * 4, &bgra, || true);
            if !submitted {
                assert!(host.video(&[0, 0, 1, 0x41, 2], w, height, 1, false));
            }
            samples += 1;
            if samples == 3 {
                // Creating the reference must not head-of-line block
                // the opposite direction until the last chunk arrives.
                assert!(!submitted);
                viewer.input(click);
                viewer.input(release);
            }
        }
        for m in host.media.lock().unwrap().try_iter() {
            let Media::Input(i) = m else { panic!() };
            inputs.push(i);
            host.space.notify_one();
        }
        for m in viewer.media.lock().unwrap().try_iter() {
            let Media::Video(frame) = m else { panic!() };
            viewer.video_consumed();
            viewer.space.notify_one();
            if frame.codec == crate::desktop::RGB {
                assert!(frame.data.as_ref() == bgra);
                assert_eq!(inputs, [click, release]);
                return;
            }
        }
        sleep(Duration::from_millis(6)).await;
    }
}

async fn tcp_detail_during_input() {
    let viewer_flags = SHARP | TCP_ONLY;
    let cfg = Config {
        flags: viewer_flags,
        max_edge: 3840,
        ..CFG
    };
    let target = reserve_loopback().local_addr().unwrap();
    let (mut host, hc) = Session::new(true, cfg);
    Arc::get_mut(&mut host).unwrap().bind_ip = Some(target.ip());
    let (viewer, vc) = Session::new(false, Config { platform: 2, ..cfg });
    let host_task = host.run(String::new(), target.port(), "38295741".into(), hc);
    let viewer_task = async {
        event(&host, READY).await;
        viewer
            .run(target.to_string(), 0, "38295741".into(), vc)
            .await
    };
    let exercise = async {
        event(&host, APPROVE).await;
        host.approved.notify_one();
        event(&viewer, LIVE).await;
        let capture = event(&host, LIVE).await.config;
        assert_eq!(host.stats().transport, 2);
        assert!(host.sharp() && viewer.feature(SHARP) && capture.flags & SHARP != 0);
        assert_eq!(host.wants(), 2);
        assert!(host.video(&[0, 0, 1, 0x65, 1], 3840, 2160, 1, true));
        verify_uhd_rgb_and_click(&host, &viewer).await;
        viewer.cancel.notify_one();
    };
    let (host_result, viewer_result, ()) = tokio::join!(host_task, viewer_task, exercise);
    host_result.unwrap();
    viewer_result.unwrap();
}

#[tokio::test]
async fn uhd_original_colors_survive_tcp_without_holding_up_buttons() {
    timeout(Duration::from_secs(8), tcp_detail_during_input())
        .await
        .expect("no exact RGB update or clean shutdown on TCP");
}

mod blackout;
