//! The gateway forwards only the paired loopback sockets. Cutting the UDP leg
//! leaves both the real QUIC transport and the TCP/TLS fallback unaware of the
//! failure, as opposed to injecting an EOF into a test reader.
use super::*;
use tokio::net::tcp::{ReadHalf, WriteHalf};
use tokio::net::{TcpListener, TcpStream, UdpSocket as Datagram};

// A small request/response fixture. Delay each direction independently so a
// TCP proof has to wait for the simulated round trips too.
async fn forward(mut reader: ReadHalf<'_>, mut writer: WriteHalf<'_>, delay: Duration) {
    let mut bytes = [0; 8192];
    while let Ok(n) = reader.read(&mut bytes).await {
        if n == 0 {
            break;
        }
        if !delay.is_zero() {
            sleep(delay).await;
        }
        if writer.write_all(&bytes[..n]).await.is_err() {
            break;
        }
    }
}

async fn blackout(delay: Duration) {
    let route = reserve_loopback();
    let endpoint = route.local_addr().unwrap();
    route.set_nonblocking(true).unwrap();
    let udp = Arc::new(Datagram::from_std(route).unwrap());
    let tcp = TcpListener::bind(endpoint).await.unwrap();
    let host_port = port();
    let mut viewer_port = port();
    while viewer_port == host_port {
        viewer_port = port();
    }
    let source = SocketAddr::new(endpoint.ip(), host_port);
    let sink = SocketAddr::new(endpoint.ip(), viewer_port);
    let disconnected = AtomicBool::new(false);
    let lost = AtomicU32::new(0);
    let forward_udp = async {
        let mut data = vec![0; 65536];
        loop {
            let (n, from) = udp.recv_from(&mut data).await.unwrap();
            let to = if from == source {
                sink
            } else if from == sink {
                source
            } else {
                continue;
            };
            if disconnected.load(Relaxed) {
                lost.fetch_add(1, Relaxed);
                continue;
            }
            if delay.is_zero() {
                udp.send_to(&data[..n], to).await.unwrap();
            } else {
                let bytes = data[..n].to_vec();
                let sock = udp.clone();
                tokio::spawn(async move {
                    sleep(delay).await;
                    sock.send_to(&bytes, to).await.unwrap();
                });
            }
        }
    };
    let forward_tcp = async {
        loop {
            let (mut client, _) = tcp.accept().await.unwrap();
            let Ok(mut server) = TcpStream::connect(source).await else {
                continue;
            };
            client.set_nodelay(true).unwrap();
            server.set_nodelay(true).unwrap();
            let (from_client, to_client) = client.split();
            let (from_server, to_server) = server.split();
            tokio::select! {
                _ = forward(from_client, to_server, delay) => {},
                _ = forward(from_server, to_client, delay) => {},
            }
        }
    };

    let cfg = Config {
        flags: SHARP | ADAPTIVE,
        max_edge: 3840,
        ..CFG
    };
    let (mut h, hc) = Session::new(true, cfg);
    Arc::get_mut(&mut h).unwrap().bind_ip = Some(source.ip());
    let (v, vc) = Session::new(false, Config { platform: 2, ..cfg });
    let host = h.run(String::new(), host_port, "35196247".into(), hc);
    let viewer = async {
        event(&h, READY).await;
        v.run(endpoint.to_string(), viewer_port, "35196247".into(), vc)
            .await
    };
    let exercise = async {
        event(&h, APPROVE).await;
        h.approved.notify_one();
        tokio::join!(event(&h, LIVE), event(&v, LIVE));
        assert_eq!((h.stats().transport, v.stats().transport), (1, 1));
        assert!(h.sharp() && v.feature(SHARP));
        let key = async |seq| {
            assert_eq!(h.wants(), 2);
            assert!(h.video(&[0, 0, 1, 0x65, seq], 3840, 2160, 1, true));
            loop {
                if let Ok(Media::Video(frame)) = v.media.lock().unwrap().try_recv() {
                    assert!(frame.key);
                    assert_eq!(frame.data[4], seq);
                    v.video_consumed();
                    v.space.notify_one();
                    return;
                }
                sleep(Duration::from_millis(2)).await;
            }
        };
        key(1).await;
        // Healthy heartbeats first. A quiet desktop by itself is not a loss.
        sleep(Duration::from_millis(1050)).await;
        assert!(h.stats().rtt_ms > 0 && v.stats().rtt_ms > 0);
        assert_eq!(h.stats().pending, 0);
        let cut = Instant::now();
        disconnected.store(true, Relaxed);
        event(&v, RECONNECTING).await;
        let click = Input {
            kind: 3,
            x: 1,
            y: 1,
        };
        let release = Input { y: 0, ..click };
        v.input(click);
        v.input(release);
        event(&h, RECONNECTING).await;
        let detected = cut.elapsed();
        tokio::join!(event(&h, RESUMED), event(&v, RESUMED));
        let rejoined = cut.elapsed();
        assert_eq!((h.stats().transport, v.stats().transport), (2, 2));
        assert!(h.sharp() && v.feature(SHARP));
        assert_eq!((h.stats().rejoins, v.stats().rejoins), (1, 1));
        assert_eq!(v.stats().replayed, 2);
        key(2).await;
        let mut inputs = Vec::new();
        while inputs.len() < 3 {
            for item in h.media.lock().unwrap().try_iter() {
                let Media::Input(i) = item else { panic!() };
                inputs.push(i);
                h.space.notify_one();
            }
            if inputs.len() < 3 {
                sleep(Duration::from_millis(2)).await;
            }
        }
        assert!(matches!(inputs[0], Input { kind: RESET, .. }));
        assert_eq!(inputs[1..], [click, release]);
        let restored = cut.elapsed();
        println!(
            "silent UDP loss: RTT={} ms detected={} ms TCP resumed={} ms input+IDR={} ms retries={} lost={}",
            (delay * 2).as_millis(),
            detected.as_millis(),
            rejoined.as_millis(),
            restored.as_millis(),
            v.stats().attempt,
            lost.load(Relaxed)
        );
        assert!(lost.load(Relaxed) > 0);
        // Leave room for TLS, the mutual proof and a fresh video ACK on
        // the delayed path. A successful transport alone is not a refresh.
        assert!(
            restored < Duration::from_millis(3000) + delay * 28,
            "healthy loopback TCP was available throughout the UDP outage"
        );
        verify_uhd_rgb_and_click(&h, &v).await;
        println!("4K lossless reference rebuilt on TCP, exact pixels verified after {} ms from interruption", cut.elapsed().as_millis());
        v.cancel.notify_one();
    };

    tokio::select! {
        _ = forward_udp => unreachable!(),
        _ = forward_tcp => unreachable!(),
        results = async { tokio::join!(host, viewer, exercise) } => {
            results.0.unwrap();
            results.1.unwrap();
            for peer in [&h, &v] {
                assert!(peer.events.lock().unwrap().try_iter()
                    .all(|e| !matches!(e.kind, RECONNECTING | APPROVE | RESUMED)));
            }
        }
    }
}

#[tokio::test]
async fn silent_udp_loss_restores_the_existing_desktop_over_tcp() {
    timeout(Duration::from_secs(12), blackout(Duration::ZERO))
        .await
        .expect("session did not recover or stop");
}

#[tokio::test]
async fn silent_udp_loss_with_a_hundred_ms_path_restores_clicks_and_video() {
    timeout(Duration::from_secs(14), blackout(Duration::from_millis(50)))
        .await
        .expect("delayed session did not recover or stop");
}
