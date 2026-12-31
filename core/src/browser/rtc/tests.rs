use super::*;
use std::net::Ipv4Addr;

const LOCAL: IpAddr = IpAddr::V4(Ipv4Addr::LOCALHOST);
pub(crate) fn offer() -> String {
    let fp = ["01"; 32].join(":");
    format!("v=0\r\no=- 1234 1 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\n\
a=group:BUNDLE 0 1\r\n\
a=ice-ufrag:demo\r\na=ice-pwd:local-test-only-0123456789012\r\n\
a=fingerprint:sha-256 {fp}\r\na=setup:actpass\r\n\
m=video 9 UDP/TLS/RTP/SAVPF 102 103\r\nc=IN IP4 0.0.0.0\r\na=mid:0\r\na=recvonly\r\na=rtcp-mux\r\n\
a=rtpmap:102 H264/90000\r\na=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n\
a=rtcp-fb:102 nack\r\na=rtcp-fb:102 nack pli\r\na=rtpmap:103 rtx/90000\r\na=fmtp:103 apt=102\r\n\
m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\nc=IN IP4 0.0.0.0\r\na=mid:1\r\na=sctp-port:5000\r\n")
}

#[test]
fn video_playout_delay_follows_the_receiver_offer() {
    let valid = offer();
    let extension = "a=extmap:6 http://www.webrtc.org/experiments/rtp-hdrext/playout-delay";
    let (_, answer) = RtcPeer::accept(&valid, LOCAL, LOCAL, false).unwrap();
    assert!(!answer.contains("playout-delay"));
    let with_delay = valid.replace("a=recvonly", &format!("a=recvonly\r\n{extension}"));
    let (_, answer) = RtcPeer::accept(&with_delay, LOCAL, LOCAL, false).unwrap();
    assert!(answer.lines().any(|line| line == extension));
}

#[test]
fn only_encrypted_receiving_tracks_and_one_input_transport_are_accepted() {
    let valid = offer();
    let (_, answer) = RtcPeer::accept(&valid, LOCAL, LOCAL, false).unwrap();
    assert!(answer.contains("a=ice-lite"));
    assert!(answer.contains("a=sendonly"));
    assert!(answer.contains("a=rtcp-fb:102 nack"));
    assert!(answer.contains("a=fingerprint:sha-256"));
    assert!(answer.contains("a=candidate:"));
    for invalid in [
        valid.replace("a=recvonly", "a=sendrecv"),
        valid.replace("a=recvonly", "a=sendonly"),
        valid.replace("a=mid:1", "a=mid:0"),
        valid.replace("packetization-mode=1", "packetization-mode=0"),
        valid.replace("a=fingerprint:", "a=x:"),
        valid.replace("UDP/TLS/RTP/SAVPF", "RTP/AVP"),
        valid.replace("UDP/DTLS/SCTP", "TCP/DTLS/SCTP"),
        valid.replace("m=application", "m=video"),
        valid.repeat(200),
    ] {
        assert!(RtcPeer::accept(&invalid, LOCAL, LOCAL, false).is_err());
    }
    assert!(RtcPeer::accept(&valid, Ipv4Addr::UNSPECIFIED.into(), LOCAL, false).is_err());
    assert!(RtcPeer::accept(&valid, LOCAL, Ipv4Addr::BROADCAST.into(), false).is_err());
}

#[tokio::test]
async fn waiting_for_approved_peer_is_cancel_safe_and_never_probes_offer_candidates() {
    let decoy = std::net::UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    decoy.set_nonblocking(true).unwrap();
    let n = decoy.local_addr().unwrap().port();
    let raw = offer().replace(
        "a=mid:0",
        &format!("a=mid:0\r\na=candidate:1234 1 udp 2122260223 127.0.0.1 {n} typ host"),
    );
    let (mut peer, answer) = RtcPeer::accept(&raw, LOCAL, LOCAL, false).unwrap();
    for _ in 0..3 {
        assert!(
            tokio::time::timeout(std::time::Duration::from_millis(12), peer.next())
                .await
                .is_err()
        );
    }
    assert!(answer.contains("typ host"));
    assert_eq!(
        decoy.recv_from(&mut [0; 2048]).unwrap_err().kind(),
        std::io::ErrorKind::WouldBlock
    );
    assert!(peer.send(&[1; 257]).is_err());
}

#[test]
fn the_offer_cannot_mix_unrelated_ice_or_dtls_transports() {
    let input = offer();
    let another = ["23"; 32].join(":");
    for bad in [
        input.replace("a=mid:1", "a=mid:1\r\na=ice-ufrag:other"),
        input.replace("a=ice-ufrag:demo", "a=ice-ufrag:x"),
        input.replace("local-test-only-0123456789012", "short"),
        input.replace(
            "a=mid:1",
            &format!("a=mid:1\r\na=fingerprint:sha-256 {another}"),
        ),
        input.replace("a=rtcp-mux", "a=rtcp-rsize"),
        input.replace("a=sctp-port:5000", "a=sctp-port:5000\r\na=sctp-port:5001"),
    ] {
        assert!(RtcPeer::accept(&bad, LOCAL, LOCAL, false).is_err());
    }
}

#[tokio::test]
async fn an_expired_or_misdirected_peer_does_not_send() {
    fn assert_send<T: Send>() {}
    assert_send::<RtcPeer>();
    let other = IpAddr::V4(Ipv4Addr::new(127, 0, 0, 2));
    let (mut peer, _) = RtcPeer::accept(&offer(), LOCAL, other, false).unwrap();
    let decoy = std::net::UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    decoy.set_nonblocking(true).unwrap();
    let tx = Transmit {
        proto: Protocol::Udp,
        source: peer.ports[0].local,
        destination: decoy.local_addr().unwrap(),
        contents: vec![0; 20].into(),
    };
    assert!(peer.transmit(&tx).is_err());
    assert_eq!(
        decoy.recv_from(&mut [0; 64]).unwrap_err().kind(),
        std::io::ErrorKind::WouldBlock
    );
    peer.expires = Instant::now();
    assert!(matches!(peer.next().await.unwrap(), BrowserEvent::Closed));
}

#[tokio::test]
async fn full_ice_learns_a_hidden_loopback_peer_and_exchanges_authenticated_input() {
    browser_exchange(false).await;
}

#[tokio::test]
async fn full_ice_can_punch_after_losing_the_first_check_with_only_mapped_candidates() {
    browser_exchange(true).await;
}

async fn browser_exchange(mapped: bool) {
    use str0m::{
        change::SdpAnswer,
        media::{Direction, MediaKind},
    };
    let socket = tokio::net::UdpSocket::bind((Ipv4Addr::LOCALHOST, 0))
        .await
        .unwrap();
    let local = socket.local_addr().unwrap();
    let mut client = RtcConfig::new()
        .set_crypto_provider(Arc::new(str0m::crypto::from_feature_flags()))
        .set_fingerprint_verification(true)
        .clear_codecs()
        .enable_h264(true)
        .build(Instant::now());
    client
        .add_local_candidate(Candidate::host(local, "udp").unwrap())
        .unwrap();
    let mut change = client.sdp_api();
    change.add_media(MediaKind::Video, Direction::RecvOnly, None, None, None);
    let channel = change.add_channel("input".into());
    let (offer, pending) = change.apply().unwrap();
    // A browser can conceal every host address behind an mDNS label.
    let raw = offer
        .to_sdp_string()
        .lines()
        .map(|line| {
            if line.starts_with("a=candidate:") {
                "a=candidate:1 1 udp 2113929471 hidden.local 50000 typ host"
            } else {
                line
            }
        })
        .collect::<Vec<_>>()
        .join("\r\n")
        + "\r\n";
    let alias = mapped.then(|| UdpSocket::bind((LOCAL, 0)).unwrap());
    let (mut host, answer) = if let Some(external) = &alias {
        let std::net::SocketAddr::V4(addr) = external.local_addr().unwrap() else {
            unreachable!()
        };
        RtcPeer::mapped_fixture(&raw, &socket, addr).await
    } else {
        RtcPeer::direct(&raw, false, LOCAL, LOCAL).await.unwrap()
    };
    assert!(!answer.contains("a=ice-lite"));
    assert_eq!(answer.contains("typ srflx"), mapped);
    assert_eq!(host.direct_kind(), 0);
    let dest = host.ports[0].local;
    let visible = alias.as_ref().map_or(dest, |s| s.local_addr().unwrap());
    assert!(dest.ip().is_loopback());
    client
        .sdp_api()
        .accept_answer(pending, SdpAnswer::from_sdp_string(&answer).unwrap())
        .unwrap();
    let mut buffer = [0; 8192];
    let mut connected = false;
    let mut forged = None;
    tokio::time::timeout(Duration::from_secs(5), async {
        loop {
            let at = loop {
                match client.poll_output().unwrap() {
                    Output::Timeout(at) => break at,
                    Output::Transmit(tx) => {
                        assert_eq!(tx.destination, visible);
                        if !mapped && forged.is_none() {
                            // A Binding request with the right ufrag but an invalid
                            // MESSAGE-INTEGRITY must not elicit a reply or a probe.
                            let mut invalid = tx.contents.to_vec();
                            let at = invalid.windows(4).position(|b| b == [0, 8, 0, 20]).unwrap();
                            invalid[at + 4] ^= 1;
                            let fake = Receive::new(Protocol::Udp, local, dest, &invalid).unwrap();
                            assert!(!host.rtc.accepts(&Input::Receive(Instant::now(), fake)));
                            socket.send_to(&invalid, dest).await.unwrap();
                            assert!(tokio::time::timeout(Duration::from_millis(15), host.next()).await.is_err());
                            assert!(tokio::time::timeout(Duration::from_millis(10), socket.recv_from(&mut buffer)).await.is_err());
                            forged = Some(invalid);
                        }
                        socket.send_to(&tx.contents, dest).await.unwrap();
                    }
                    Output::Event(Event::ChannelOpen(id, _)) => {
                        assert_eq!(id, channel);
                        assert!(client.channel(id).unwrap().write(true, b"PING").unwrap());
                    }
                    Output::Event(Event::ChannelData(data)) => {
                        assert_eq!(data.data, b"PONG");
                        return;
                    }
                    Output::Event(_) => {}
                }
            };
            tokio::select! {
                event = host.next() => match event.unwrap() {
                    BrowserEvent::Connected => {
                        assert!(!connected);
                        connected = true;
                        assert_eq!(host.direct_kind(), if mapped { 3 } else { 1 });
                    }
                    BrowserEvent::Input(data) => {
                        assert!(connected);
                        assert_eq!(data, b"PING");
                        host.send(b"PONG").unwrap();
                    }
                    BrowserEvent::Closed => panic!("premature ICE disconnect"),
                    _ => {}
                },
                read = socket.recv_from(&mut buffer) => {
                    let (len, source) = read.unwrap();
                    assert_eq!(source, dest);
                    let packet = Receive::new(Protocol::Udp, visible, local, &buffer[..len]).unwrap();
                    client.handle_input(Input::Receive(Instant::now(), packet)).unwrap();
                }
                _ = tokio::time::sleep_until(at.into()) => {
                    client.handle_input(Input::Timeout(Instant::now())).unwrap();
                }
            }
        }
    }).await.unwrap();
    assert!(connected);
    if mapped {
        return;
    }
    // Traffic from the selected source alone is not a DC heartbeat.
    let expiry = host.expires;
    let bytes = forged.unwrap();
    let fake = Receive::new(Protocol::Udp, local, dest, &bytes).unwrap();
    assert!(host.rtc.accepts(&Input::Receive(Instant::now(), fake)));
    socket.send_to(&bytes, dest).await.unwrap();
    assert!(tokio::time::timeout(Duration::from_millis(15), async {
        loop {
            if matches!(host.next().await.unwrap(), BrowserEvent::Closed) {
                break;
            }
        }
    })
    .await
    .is_err());
    assert_eq!(host.expires, expiry);
}

#[tokio::test]
async fn queued_rtp_fragments_are_sent_once_in_sequence_after_backpressure() {
    let (mut peer, _) = RtcPeer::accept(&offer(), LOCAL, LOCAL, false).unwrap();
    let sink = tokio::net::UdpSocket::bind((LOCAL, 0)).await.unwrap();
    // Enough packets to make a second burst necessary. A successful send
    // consumes exactly one element; a blocked send must preserve its head.
    for sequence in 0u8..48 {
        let mut bytes = vec![0; 1140];
        bytes[..4].copy_from_slice(&[0x80, 102, 0, sequence]);
        peer.pending.push_back(Transmit {
            proto: Protocol::Udp,
            source: peer.ports[0].local,
            destination: sink.local_addr().unwrap(),
            contents: bytes.into(),
        });
    }
    let sent = tokio::time::timeout(Duration::from_secs(3), peer.next())
        .await
        .unwrap()
        .unwrap();
    assert!(matches!(sent, BrowserEvent::Writable));
    let mut packet = [0u8; 1200];
    for expected in 0u8..48 {
        let (len, from) = tokio::time::timeout(Duration::from_secs(1), sink.recv_from(&mut packet))
            .await
            .unwrap()
            .unwrap();
        assert_eq!(from, peer.ports[0].local);
        assert_eq!(len, 1140);
        assert_eq!(packet[3], expected);
    }
    assert!(peer.pending.is_empty());
}

#[tokio::test]
async fn a_hard_socket_write_error_surfaces_as_a_closed_path() {
    let (mut peer, _) = RtcPeer::accept(&offer(), LOCAL, LOCAL, false).unwrap();
    // A real, local send failure without disabling any interface or
    // transmitting a packet. Oversized UDP datagrams fail synchronously.
    let sink = std::net::UdpSocket::bind((LOCAL, 0)).unwrap();
    let tx = Transmit {
        proto: Protocol::Udp,
        source: peer.ports[0].local,
        destination: sink.local_addr().unwrap(),
        contents: vec![0; 65536].into(),
    };
    assert!(peer.transmit(&tx).is_ok());
    assert!(peer.closing);
    assert!(matches!(peer.next().await.unwrap(), BrowserEvent::Closed));
}
