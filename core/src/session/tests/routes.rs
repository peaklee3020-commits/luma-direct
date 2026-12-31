// Verify the actual desktop preference (not just the transport helper).
use super::*;
use std::net::Ipv4Addr;
use tokio::net::TcpListener;

fn profile(flags: u32) -> Config {
    Config {
        platform: 1,
        max_edge: 3840,
        fps: 60,
        mbps: 100,
        codec: 1,
        flags,
    }
}

#[tokio::test]
async fn only_the_controller_chooses_transport_in_all_nine_preference_combinations() {
    timeout(Duration::from_secs(22), async {
        for (server, viewer, blocked) in [
            (UDP_ONLY, UDP_ONLY, false),
            (TCP_ONLY, TCP_ONLY, false),
            (0, 0, false),
            (UDP_ONLY, 0, false),
            (0, UDP_ONLY, false),
            (TCP_ONLY, 0, false),
            (TCP_ONLY, UDP_ONLY, false),
            (0, TCP_ONLY, false),
            (UDP_ONLY, TCP_ONLY, false),
            (UDP_ONLY, 0, true),
        ] {
            // Both desktop apps advertise an inbound capability ceiling, not
            // the profile last used to control another computer. Deliberately
            // disagree on the non-permission settings in both directions.
            let preferences = SHARP | MAP | ADAPTIVE;
            let requested = if viewer == UDP_ONLY { 0 } else { preferences };
            let grants = match server {
                TCP_ONLY => 0,
                UDP_ONLY => VIEW_ONLY | CLIP | FILES,
                _ => AUDIO | CLIP | FILES,
            };
            let config = Config {
                fps: 120,
                mbps: 150,
                ..profile(server | (preferences ^ requested) | grants)
            };
            let tcp = viewer == TCP_ONLY;
            let (mut host, inbound) = Session::new(true, config);
            let request = Config {
                platform: 2,
                max_edge: if tcp { 2560 } else { 3840 },
                mbps: if tcp { 64 } else { 100 },
                ..profile(viewer | requested | AUDIO | CLIP | FILES)
            };
            let (mut client, outbound) = Session::new(false, request);
            let h = Arc::get_mut(&mut host).unwrap();
            h.bind_ip = Some(Ipv4Addr::LOCALHOST.into());
            h.use_desktop_routes();
            Arc::get_mut(&mut client).unwrap().use_desktop_routes();
            let target = SocketAddr::from((Ipv4Addr::LOCALHOST, port()));
            let _busy = if blocked {
                Some(tokio::net::UdpSocket::bind(target).await.unwrap())
            } else {
                None
            };
            let serve = host.clone();
            let share = tokio::spawn(async move {
                serve
                    .run(String::new(), target.port(), "14521873".into(), inbound)
                    .await
            });
            let status = event(&host, READY).await;
            assert!(status
                .text
                .contains(if tcp || blocked { "TCP" } else { "UDP" }));
            if !blocked {
                assert!(status.text.contains("UDP / TCP"));
            }
            assert_eq!(host.config.flags & (TCP_ONLY | UDP_ONLY), 0);
            let enter = client.clone();
            let view = tokio::spawn(async move {
                enter
                    .run(target.to_string(), 0, "14521873".into(), outbound)
                    .await
            });
            event(&host, APPROVE).await;
            assert_eq!(host.stats().routes, 0);
            assert_eq!(client.stats().routes, 0);
            host.approved.notify_one();
            for side in [&host, &client] {
                let cfg = event(side, LIVE).await.config;
                assert_eq!(cfg.max_edge, request.max_edge);
                assert_eq!(cfg.mbps, request.mbps);
                assert_eq!(cfg.fps, request.fps);
                assert_eq!(cfg.flags & preferences, requested);
                assert_eq!(
                    cfg.flags & (AUDIO | CLIP | FILES | VIEW_ONLY),
                    if grants & VIEW_ONLY != 0 {
                        VIEW_ONLY
                    } else {
                        grants
                    }
                );
            }
            for s in [&host, &client] {
                assert_eq!(s.stats().transport, if tcp || blocked { 2 } else { 1 });
                if tcp {
                    assert_eq!(s.stats().routes, 0);
                } else {
                    assert!(s.stats().origin_rtt_us > 0, "LIVE before verified path");
                    assert!(s.stats().route_rtt_us > 0);
                    assert_eq!(s.stats().routes, 1);
                    assert_eq!(s.stats().route, if blocked { 4 } else { 0 });
                    assert_eq!(s.peer_udp_only.load(Relaxed), viewer == UDP_ONLY);
                    assert_eq!(s.stats().detail_version, 7);
                }
            }
            client.cancel.notify_one();
            share.await.unwrap().unwrap();
            view.await.unwrap().unwrap();
            assert_eq!(host.stats().routes, 0);
            assert_eq!(client.stats().routes, 0);
        }
    })
    .await
    .expect("native entry, authentication, path replies and cleanup");
}

#[tokio::test]
async fn missing_udp_never_turns_into_a_tcp_login_or_resume() {
    let tcp = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let ip = tcp.local_addr().unwrap();
    let (mut client, _) = Session::new(false, profile(UDP_ONLY));
    Arc::get_mut(&mut client).unwrap().use_desktop_routes();
    let login = client.client_pair(ip, 0, "14521873");
    tokio::select! {
        x=login=>assert!(x.is_err_and(|e|e.to_string().contains("UDP"))),
        _=tcp.accept()=>panic!("unexpected TCP login"),
        _=sleep(Duration::from_secs(4))=>panic!("UDP failure must be bounded"),
    }
}
