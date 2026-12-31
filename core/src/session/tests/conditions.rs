//! Exercises only loopback sockets. This fixture is excluded from the binary.
//! Start with clean traffic, then add jitter, loss and a short dual-direction outage.
use super::*;
use tokio::net::UdpSocket as AsyncSocket;

async fn exercise(mixed: bool) {
    let channel = Arc::new(AsyncSocket::bind("127.0.0.1:0").await.unwrap());
    let address = channel.local_addr().unwrap();
    let p = port();
    let mut q = port();
    while q == p {
        q = port()
    }
    let source = SocketAddr::from(([127, 0, 0, 1], p));
    let sink = SocketAddr::from(([127, 0, 0, 1], q));
    let dropped = Arc::new(AtomicU32::default());
    let stage = Arc::new(AtomicU32::default());
    let network = tokio::spawn({
        let stage = stage.clone();
        let dropped = dropped.clone();
        async move {
            let mut data = [0; 65536];
            let mut n = 0;
            loop {
                let (len, from) = channel.recv_from(&mut data).await.unwrap();
                let to = if from == source {
                    sink
                } else if from == sink {
                    source
                } else {
                    continue;
                };
                n += 1;
                let kind = stage.load(Relaxed);
                if kind == 2 || (kind == 1 && n % 200 == 0) {
                    dropped.fetch_add(1, Relaxed);
                    continue;
                }
                let socket = channel.clone();
                let bytes = data[..len].to_vec();
                let delay = if kind == 1 { 7 + (n / 29) % 5 } else { 7 };
                tokio::spawn(async move {
                    sleep(Duration::from_millis(delay)).await;
                    socket.send_to(&bytes, to).await.unwrap();
                });
            }
        }
    });
    let cfg = Config {
        platform: 2,
        max_edge: 1920,
        fps: 60,
        mbps: 12,
        codec: 1,
        flags: ADAPTIVE | MAP | if mixed { AUDIO | CLIP } else { 0 },
    };
    let (h, hc) = Session::new(true, cfg);
    let (v, vc) = Session::new(false, Config { platform: 1, ..cfg });
    let host = tokio::spawn({
        let h = h.clone();
        async move { h.run(address.to_string(), p, "27582491".into(), hc).await }
    });
    event(&h, READY).await;
    let viewer = tokio::spawn({
        let v = v.clone();
        async move { v.run(address.to_string(), q, "27582491".into(), vc).await }
    });
    event(&h, APPROVE).await;
    h.approved.notify_one();
    event(&v, LIVE).await;
    assert_eq!(v.stats().transport, 1);
    let mut ticks = interval(Duration::from_millis(2));
    ticks.set_missed_tick_behavior(MissedTickBehavior::Skip);
    let start = Instant::now();
    let mut next_video = 0;
    let mut next_key = 0;
    let mut frame = vec![37; 16_000];
    frame[..5].copy_from_slice(&[0, 0, 0, 1, 0x65]);
    let mut sent = 0u32;
    let mut received = 0u32;
    let mut moves = 0;
    let mut inputs = 0;
    let mut peak = 0;
    let mut minimum = 12_000;
    let mut after = 0;
    let mut expected = Vec::new();
    let mut actual = Vec::new();
    let mut audio_sent = 0u32;
    let mut last_packet = None;
    let mut audio_received = 0;
    let mut audio_after = 0;
    let mut copied = false;
    let text = "桌面共享".repeat(if mixed { 87000 } else { 1 });
    let reverse = "clipboard".repeat(if mixed { 116000 } else { 1 });
    let mut timings = Vec::new();
    let mut delays = Vec::new();
    loop {
        ticks.tick().await;
        let ms = start.elapsed().as_millis();
        stage.store(
            match ms {
                0..=800 => 0,
                801..=1450 => 1,
                1451..=1750 => 2,
                1751..=2200 => 1,
                _ => 0,
            },
            Relaxed,
        );
        if mixed {
            if ms >= 1000 && !copied {
                assert!(h.clipboard.publish(crate::exchange::TEXT, text.as_bytes()));
                assert!(v
                    .clipboard
                    .publish(crate::exchange::TEXT, reverse.as_bytes()));
                copied = true;
            }
            if ms < 4200 && ms >= u128::from(audio_sent) * 10 {
                let mut b = vec![11; 218];
                b[..4].copy_from_slice(&audio_sent.to_be_bytes());
                h.audio.push(b.into());
                audio_sent += 1;
            }
            while let Some(mut b) = v.audio.pop(false) {
                let seq = b.get_u32();
                assert!(last_packet.is_none_or(|n| seq > n));
                last_packet = Some(seq);
                audio_received += 1;
                if ms > 2500 {
                    audio_after += 1;
                }
            }
        }
        if ms < 4200 {
            if ms >= next_video {
                next_video = ms + 16;
                if h.wants() != 0 {
                    frame[5..9].copy_from_slice(&sent.to_be_bytes());
                    assert!(h.video(&frame, 1920, 1080, 1, true));
                    sent += 1;
                }
            }
            if ms >= next_key {
                let down = expected.len() % 2 == 0;
                v.input(Input {
                    kind: 5,
                    x: 227,
                    y: down.into(),
                });
                expected.push(Input {
                    kind: 5,
                    x: 224,
                    y: down.into(),
                });
                next_key = ms + 95;
            }
            v.input(Input {
                kind: 2,
                x: 1,
                y: -1,
            });
            timings.push(ms);
            moves += 1;
        }
        for m in h.media.lock().unwrap().try_iter() {
            let Media::Input(i) = m else { panic!() };
            if i.kind == 2 {
                delays.push(ms - timings[inputs as usize]);
                inputs += i.x;
            } else {
                actual.push(i)
            }
        }
        for m in v.media.lock().unwrap().try_iter() {
            let Media::Video(f) = m else { panic!() };
            v.space.notify_one();
            v.video_consumed();
            assert_eq!(&f.data[5..9], &received.to_be_bytes());
            received += 1;
            if ms > 2500 {
                after += 1
            }
        }
        peak = peak.max(sent - received);
        minimum = minimum.min(h.stats().target_kbps);
        assert!(!host.is_finished() && !viewer.is_finished());
        let copied_both = !mixed
            || (h.clipboard.incoming.lock().unwrap().is_some()
                && v.clipboard.incoming.lock().unwrap().is_some());
        if ms >= 4250 && inputs == moves && actual == expected && received == sent && copied_both {
            break;
        }
        assert!(ms < 7500, "queue failed to drain after network recovery");
    }
    if mixed {
        assert!(audio_after > 50 && audio_received > 180);
        assert_eq!(
            h.clipboard.incoming.lock().unwrap().take().unwrap().data,
            reverse
        );
        assert_eq!(
            v.clipboard.incoming.lock().unwrap().take().unwrap().data,
            text
        );
        delays.sort_unstable();
        println!("mixed desktop + audio {audio_received}/{audio_sent} packets ({audio_after} after recovery), clipboard {} + {} bytes intact, input delivery median {} ms, p95 {} ms incl. outage",text.len(),reverse.len(),delays[delays.len()/2],delays[delays.len()*95/100]);
    }
    let loss = dropped.load(Relaxed);
    println!("lost {loss} datagrams including 300 ms outage, frames {received}/{sent} (after recovery {after}), max pending {peak}, inputs {inputs}/{moves}, keys {}, lowest target {minimum} kbps",actual.len());
    assert!(loss > 0 && after > 30 && minimum < 12_000);
    assert!(peak <= 8, "unbounded backlog");
    assert_eq!(h.stats().dropped, 0);
    assert_eq!(v.stats().dropped, 0);
    network.abort();
    host.abort();
    viewer.abort();
}
#[tokio::test]
async fn quic_recovers_from_loss_and_jitter() {
    timeout(Duration::from_secs(12), exercise(false))
        .await
        .unwrap();
}

#[tokio::test]
async fn quic_recovers_with_concurrent_audio_clipboard_and_input() {
    timeout(Duration::from_secs(12), exercise(true))
        .await
        .unwrap();
}

// Keep the same authenticated desktop when the underlying QUIC socket is lost.
// Mutating the receiver to admit an already confirmed input twice must fail.
#[tokio::test]
async fn reconnects_after_a_blackout_without_replaying_confirmed_clicks() {
    let mixed = false;
    let channel = Arc::new(AsyncSocket::bind("127.0.0.1:0").await.unwrap());
    let address = channel.local_addr().unwrap();
    let p = port();
    let mut q = port();
    while q == p {
        q = port()
    }
    let source = SocketAddr::from(([127, 0, 0, 1], p));
    let sink = SocketAddr::from(([127, 0, 0, 1], q));
    let dropped = Arc::new(AtomicU32::default());
    let stage = Arc::new(AtomicU32::default());
    let network = tokio::spawn({
        let stage = stage.clone();
        let dropped = dropped.clone();
        async move {
            let mut data = [0; 65536];
            let mut n = 0;
            loop {
                let (len, from) = channel.recv_from(&mut data).await.unwrap();
                let to = if from == source {
                    sink
                } else if from == sink {
                    source
                } else {
                    continue;
                };
                n += 1;
                let kind = stage.load(Relaxed);
                if kind == 2 || (kind == 1 && n % 200 == 0) {
                    dropped.fetch_add(1, Relaxed);
                    continue;
                }
                let socket = channel.clone();
                let bytes = data[..len].to_vec();
                let delay = if kind == 1 { 7 + (n / 29) % 5 } else { 7 };
                tokio::spawn(async move {
                    sleep(Duration::from_millis(delay)).await;
                    socket.send_to(&bytes, to).await.unwrap();
                });
            }
        }
    });
    let cfg = Config {
        platform: 2,
        max_edge: 1920,
        fps: 60,
        mbps: 12,
        codec: 1,
        flags: ADAPTIVE | MAP | if mixed { AUDIO | CLIP } else { 0 },
    };
    let (h, hc) = Session::new(true, cfg);
    let (v, vc) = Session::new(false, Config { platform: 1, ..cfg });
    let host = tokio::spawn({
        let h = h.clone();
        async move { h.run(address.to_string(), p, "27582491".into(), hc).await }
    });
    event(&h, READY).await;
    let viewer = tokio::spawn({
        let v = v.clone();
        async move { v.run(address.to_string(), q, "27582491".into(), vc).await }
    });
    event(&h, APPROVE).await;
    h.approved.notify_one();
    event(&v, LIVE).await;
    assert_eq!(v.stats().transport, 1);

    let click = Input {
        kind: 3,
        x: 1,
        y: 1,
    };
    let up = Input { y: 0, ..click };
    let get_input = || async {
        timeout(Duration::from_secs(3), async {
            loop {
                if let Ok(Media::Input(i)) = h.media.lock().unwrap().try_recv() {
                    h.space.notify_one();
                    return i;
                }
                sleep(Duration::from_millis(4)).await;
            }
        })
        .await
        .unwrap()
    };
    v.input(click);
    v.input(up);
    assert_eq!(get_input().await, click);
    assert_eq!(get_input().await, up);
    stage.store(2, Relaxed);
    let lost = timeout(Duration::from_secs(7), async {
        tokio::join!(event(&v, RECONNECTING), event(&h, RECONNECTING))
    })
    .await;
    assert!(
        lost.is_ok(),
        "old stream was not replaced after a bidirectional outage"
    );
    assert_eq!(v.stats().recovering, 1);
    let move_to = Input {
        kind: MOVE,
        x: 930,
        y: 490,
    };
    v.input(move_to);
    v.input(click);
    v.input(up);
    stage.store(0, Relaxed);
    timeout(Duration::from_secs(8), async {
        tokio::join!(event(&v, RESUMED), event(&h, RESUMED))
    })
    .await
    .unwrap();
    assert_eq!(h.wants(), 2);
    assert!(!h.video(&[0, 0, 1, 1], 640, 360, 1, false));
    assert!(h.video(&[0, 0, 1, 0x65], 640, 360, 1, true));
    let mut got = vec![];
    while got.len() < 3 {
        let i = get_input().await;
        if i.kind != RESET {
            got.push(i);
        }
    }
    assert_eq!(got, vec![move_to, click, up]);
    assert_eq!(v.stats().recovering, 0);
    assert_eq!(v.stats().replayed, 3);
    assert_eq!(v.stats().rejoins, 1);
    sleep(Duration::from_millis(85)).await;
    assert!(h.media.lock().unwrap().try_recv().is_err());
    assert!(matches!(v.media.lock().unwrap().try_recv(),Ok(Media::Video(f)) if f.key));
    v.video_consumed();
    v.cancel.notify_one();
    timeout(Duration::from_secs(2), async {
        viewer.await.unwrap().unwrap();
        host.await.unwrap().unwrap();
    })
    .await
    .expect("intentional disconnect must not redial");
    network.abort();
}

#[tokio::test(flavor = "multi_thread", worker_threads = 3)]
async fn tcp_rejoins_twice_with_old_frame_held_and_stops_on_goodbye() {
    use tokio::net::{TcpListener, TcpStream};
    let gateway = TcpListener::bind(("127.0.0.1", 0)).await.unwrap();
    let address = gateway.local_addr().unwrap();
    let p = port();
    let q = port();
    let cut = Arc::new(Notify::new());
    let network = tokio::spawn({
        let cut = cut.clone();
        async move {
            loop {
                let (mut client, _) = gateway.accept().await.unwrap();
                let Ok(mut server) = TcpStream::connect(("127.0.0.1", p)).await else {
                    continue;
                };
                tokio::select! {
                    _=cut.notified()=>{}
                    _=tokio::io::copy_bidirectional(&mut client,&mut server)=>{}
                }
            }
        }
    });
    let cfg = Config {
        platform: 1,
        max_edge: 1920,
        fps: 60,
        mbps: 40,
        codec: 1,
        flags: TCP_ONLY | MAP | SHARP,
    };
    let (h, hc) = Session::new(true, cfg);
    let (v, vc) = Session::new(false, Config { platform: 2, ..cfg });
    let host = tokio::spawn({
        let h = h.clone();
        async move {
            let r = h.run("".into(), p, "55381964".into(), hc).await;
            h.report(END, format!("{r:?}"), cfg);
            r
        }
    });
    event(&h, READY).await;
    let viewer = tokio::spawn({
        let v = v.clone();
        async move {
            let r = v.run(address.to_string(), q, "55381964".into(), vc).await;
            v.report(END, format!("{r:?}"), cfg);
            r
        }
    });
    timeout(Duration::from_secs(20), async {
        event(&h, APPROVE).await;
        h.approved.notify_one();
        tokio::join!(event(&h, LIVE), event(&v, LIVE));
        for cycle in 0..=2 {
            assert_eq!(v.stats().transport, 2);
            assert!(v.modern.load(Relaxed));
            assert_eq!(h.wants(), 2);
            assert!(h.video(&[0, 0, 0, 1, 0x65, cycle], 640, 360, 1, true));
            loop {
                if let Ok(Media::Video(f)) = v.media.lock().unwrap().try_recv() {
                    assert_eq!(f.data.last(), Some(&cycle));
                    break;
                }
                sleep(Duration::from_millis(5)).await;
            }
            if cycle != 0 {
                v.video_consumed(); // delayed release from the previous generation
                sleep(Duration::from_millis(45)).await;
                assert_eq!(h.stats().pending, 1);
            }
            if cycle == 2 {
                v.video_consumed();
                break;
            }
            cut.notify_one();
            tokio::join!(event(&h, RECONNECTING), event(&v, RECONNECTING));
            tokio::join!(event(&h, RESUMED), event(&v, RESUMED));
        }
        v.cancel.notify_one();
        viewer.await.unwrap().unwrap();
        host.await.unwrap().unwrap();
    })
    .await
    .expect("two TLS reconnects");
    network.abort();
}
