use super::*;

const LOCAL: IpAddr = IpAddr::V4(Ipv4Addr::LOCALHOST);

impl RtcPeer {
    // Represent both external mappings with loopback UDP tuples. The only
    // substitution is after address filtering. Real ICE, DTLS and SCTP run
    // unmodified and neither peer can send to any public destination.
    pub(in crate::browser::rtc) async fn mapped_fixture(
        raw: &str,
        client: &tokio::net::UdpSocket,
        outside: SocketAddrV4,
    ) -> (Self, String) {
        let SocketAddr::V4(target) = client.local_addr().unwrap() else {
            unreachable!()
        };
        assert!(target.ip().is_loopback() && outside.ip().is_loopback());
        let mut web = web_ports(LOCAL, LOCAL).await.unwrap().remove(0);
        web.mapped = Some(outside);
        let mut port = Port::alternative(web, &[]).unwrap();
        let Mode::Direct(_, pairs) = &mut port.mode else {
            unreachable!()
        };
        pairs.push(Pair::new(target, 3));
        let offer = offer::parse(raw, false).unwrap();
        let (mut peer, answer) = Self::build(offer, vec![port], vec![target]).unwrap();
        // An address-restricted NAT discards this first check. No inbound
        // packet can reach the host until it has sent to the client's tuple.
        let local = peer.ports[0].local;
        consume_first_check(&mut peer, client, local).await;
        // The browser has no route to a host candidate across networks.
        let mapped = answer
            .lines()
            .filter(|s| !s.starts_with("a=candidate:") || s.contains(" typ srflx"))
            .collect::<Vec<_>>()
            .join("\r\n")
            + "\r\n";
        (peer, mapped)
    }
}

#[test]
fn only_two_distinct_public_udp_srflx_hints_can_enter_the_checklist() {
    let valid = "a=candidate:3456 1 UDP 1686052607 1.2.3.4 44444 typ srflx raddr 0.0.0.0 rport 0 generation 0 ufrag demo";
    for (from, to) in [
        (" 1 UDP", " 2 UDP"),
        ("UDP", "tcp"),
        ("1686052607", "0"),
        ("1686052607", "4294967295"),
        ("srflx", "relay"),
        ("srflx", "host"),
        ("srflx", "prflx"),
        ("44444", "1023"),
        ("44444", "65536"),
        ("44444", "+44444"),
        ("1.2.3.4", "hidden.local"),
        ("1.2.3.4", "127.0.0.1"),
        ("1.2.3.4", "10.0.0.1"),
        ("1.2.3.4", "100.68.2.1"),
        ("1.2.3.4", "::1"),
        ("1.2.3.4", "224.1.2.3"),
        ("ufrag demo", "ufrag other"),
        ("ufrag demo", "typ host"),
        ("ufrag demo", "tcptype active"),
        ("ufrag demo", "ufrag"),
        ("rport 0", "rport invalid"),
    ] {
        assert!(public_hint(&valid.replace(from, to), "demo").is_none());
    }
    let mut raw = String::from("a=ice-ufrag:demo\r\n");
    for port in ["44444", "44444", "44445", "44446"] {
        raw.push_str(&valid.replace("44444", port));
        raw.push_str("\r\n");
    }
    let hints = public_hints(&raw, &[]);
    assert_eq!(hints.len(), 2);
    assert_eq!(hints[0].port(), 44444);
    assert_eq!(hints[1].port(), 44445);
}

fn binding(source: SocketAddr, addr: SocketAddrV4, class: u8, id: u8) -> Transmit {
    let mut bytes = [0u8; 20];
    bytes[0] = class;
    bytes[1] = 1;
    bytes[4..8].copy_from_slice(&[0x21, 0x12, 0xa4, 0x42]);
    bytes[8..].fill(id);
    Transmit {
        proto: Protocol::Udp,
        source,
        destination: addr.into(),
        contents: bytes.to_vec().into(),
    }
}

#[tokio::test]
async fn public_checks_are_bounded_and_answers_must_match_socket_target_and_transaction() {
    // Exercise policy functions only. No RTC engine or send operation is
    // involved in this test. Both OS sockets are exclusively loopback.
    let mut a = web_ports(LOCAL, LOCAL).await.unwrap().remove(0);
    let b = web_ports(LOCAL, LOCAL).await.unwrap().remove(0);
    let public = "1.2.3.4:44444".parse().unwrap();
    let other = "1.2.3.4:44445".parse().unwrap();
    a.mapped = Some("2.3.4.5:55555".parse().unwrap());
    let mut mapped = Port::alternative(a, &[public, other]).unwrap();
    let unmapped = Port::alternative(b, &[public]).unwrap();
    let age = Duration::from_millis(1);
    let req = binding(mapped.local, public, 0, 1);
    let ok = binding(mapped.local, public, 1, 1);
    assert!(unmapped.outgoing(&req, age).unwrap().is_none());
    assert!(mapped.outgoing(&req, CHECK_WINDOW).unwrap().is_none());
    assert!(mapped.outgoing(&ok, age).unwrap().is_none());
    assert!(!mapped.incoming(public.into(), &ok.contents, age));
    for _ in 0..INITIAL_CHECKS {
        assert_eq!(mapped.outgoing(&req, age).unwrap(), Some(0));
        mapped.sent(&req);
    }
    assert!(mapped.outgoing(&req, age).unwrap().is_none());
    assert!(mapped.incoming(public.into(), &ok.contents, age));
    assert!(!unmapped.incoming(public.into(), &ok.contents, age));
    assert!(!mapped.incoming(other.into(), &ok.contents, age));
    assert!(!mapped.incoming(
        public.into(),
        &binding(mapped.local, public, 1, 2).contents,
        age
    ));
    assert!(!mapped.incoming(public.into(), &[22; 64], age));
    let mut data = req;
    data.contents = vec![22; 64].into();
    assert!(mapped.outgoing(&data, age).unwrap().is_none());
}

#[tokio::test]
async fn loopback_never_probes_candidates_or_replies_to_unverified_traffic() {
    let decoy = UdpSocket::bind((LOCAL, 0)).unwrap();
    decoy.set_nonblocking(true).unwrap();
    let port = decoy.local_addr().unwrap().port();
    let raw = super::super::tests::offer().replace(
        "a=mid:0",
        &format!("a=mid:0\r\na=candidate:1 1 udp 123 127.0.0.1 {port} typ host\r\na=candidate:2 1 udp 123 127.0.0.1 {port} typ srflx"),
    );
    assert!(
        RtcPeer::direct(&raw.replace("a=fingerprint:", "a=x:"), false, LOCAL, LOCAL)
            .await
            .is_err()
    );
    let (mut peer, _) = RtcPeer::direct(&raw, false, LOCAL, LOCAL).await.unwrap();
    let dest = peer.ports[0].local;
    let packet = binding(dest, SocketAddrV4::new(Ipv4Addr::LOCALHOST, port), 0, 33);
    decoy.send_to(&packet.contents, dest).unwrap();
    for bad in ["127.0.0.2:44444", "127.0.0.1:123", "10.0.0.1:55555"] {
        assert!(!peer.ports[0].incoming(bad.parse().unwrap(), &packet.contents, Duration::ZERO));
    }
    assert!(tokio::time::timeout(Duration::from_millis(50), peer.next())
        .await
        .is_err());
    assert_eq!(
        decoy.recv_from(&mut [0; 128]).unwrap_err().kind(),
        ErrorKind::WouldBlock
    );
    assert_eq!(peer.direct_kind(), 0);
}

#[tokio::test]
async fn cancelling_reads_leaves_both_sockets_available_and_identifies_the_receiving_port() {
    let mut ports = Vec::new();
    for _ in 0..2 {
        let web = web_ports(LOCAL, LOCAL).await.unwrap().remove(0);
        let mut port = Port::alternative(web, &[]).unwrap();
        port.register().unwrap();
        ports.push(port);
    }
    let sender = UdpSocket::bind((LOCAL, 0)).unwrap();
    let mut buf = [0; 16];
    for i in [1, 0] {
        assert!(
            tokio::time::timeout(Duration::from_millis(5), Port::recv(&ports, i, &mut buf))
                .await
                .is_err()
        );
        sender.send_to(b"test", ports[i].local).unwrap();
        let (index, len, source) =
            tokio::time::timeout(Duration::from_secs(1), Port::recv(&ports, 1 - i, &mut buf))
                .await
                .unwrap()
                .unwrap();
        assert_eq!(i, index);
        assert_eq!(&buf[..len], b"test");
        assert_eq!(source, sender.local_addr().unwrap());
    }
}

#[tokio::test]
async fn full_ice_initiates_checks_only_from_the_prepared_socket() {
    let receiver = tokio::net::UdpSocket::bind((LOCAL, 0)).await.unwrap();
    let SocketAddr::V4(target) = receiver.local_addr().unwrap() else {
        unreachable!()
    };
    let mut ports = Vec::new();
    for _ in 0..2 {
        let web = web_ports(LOCAL, LOCAL).await.unwrap().remove(0);
        ports.push(Port::alternative(web, &[]).unwrap());
    }
    // Substitute a loopback tuple for the already filtered remote hint.
    // This tests the actual ICE engine without a public candidate or STUN.
    let Mode::Direct(_, pairs) = &mut ports[1].mode else {
        unreachable!()
    };
    pairs.push(Pair::new(target, 3));
    let expected = ports[1].local;
    let offer = offer::parse(&super::super::tests::offer(), false).unwrap();
    let (mut peer, _) = RtcPeer::build(offer, ports, vec![target]).unwrap();
    consume_first_check(&mut peer, &receiver, expected).await;
}

async fn consume_first_check(
    peer: &mut RtcPeer,
    receiver: &tokio::net::UdpSocket,
    expected: SocketAddr,
) {
    let mut buf = [0; 1200];
    tokio::time::timeout(Duration::from_secs(3), async {
        loop {
            tokio::select! {
                packet = receiver.recv_from(&mut buf) => {
                    let (len, source) = packet.unwrap();
                    assert_eq!(source, expected);
                    assert!(matches!(wire(&buf[..len]), Wire::Request(_)));
                    break;
                }
                event = peer.next() => {
                    assert!(matches!(event.unwrap(), BrowserEvent::Metrics {..}));
                }
            }
        }
    })
    .await
    .unwrap();
    assert_eq!(peer.direct_kind(), 0);
}
