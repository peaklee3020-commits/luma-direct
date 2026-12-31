//! Run by scripts/test-heartbeat-pair.sh in two test processes.
//! No service is advertised and the test sockets stay on IPv4 loopback.
use super::*;
use heartbeat::{ld_heartbeat_poll, Heartbeat, HeartbeatEntry};
use std::io::Write;

const LOCAL: IpAddr = IpAddr::V4(Ipv4Addr::LOCALHOST);

fn serve(platform: u32) {
    let mut service = Responder::test(Some(LOCAL), vec![]);
    let dedicated = (0..16)
        .find_map(|_| {
            let s = heartbeat::socket(LOCAL)?;
            (!(49326..=49337).contains(&s.local_addr().ok()?.port())).then_some(s)
        })
        .expect("bind a private loopback port");
    let addr = dedicated.local_addr().unwrap();
    assert_eq!(addr.ip(), LOCAL);
    service.sockets.push(dedicated);
    let initial = beacon(platform, 1357, TCP_ONLY | VIEW_ONLY).unwrap();
    let resumed = beacon(platform, 1357, 0).unwrap();
    println!("local_service_port={}", addr.port());
    std::io::stdout().flush().unwrap();

    // Reply twice. Stay invisible for longer than the receive TTL, then
    // return on the same endpoint with new capabilities.
    let start = Instant::now();
    let mut paused_at = None;
    while start.elapsed() < Duration::from_secs(28) {
        service.visible =
            paused_at.is_none_or(|at: Instant| at.elapsed() >= Duration::from_millis(8200));
        let signal = if paused_at.is_some() {
            &resumed
        } else {
            &initial
        };
        service.poll_sockets(None, signal, None);
        if service.answered == 2 && paused_at.is_none() {
            paused_at = Some(Instant::now());
        }
        if service.answered == 3 {
            return;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    panic!(
        "expected two replies and a recovery, sent {}",
        service.answered
    );
}

fn observe(port: u16, other: u32) {
    assert!(port >= 49152 && !(49326..=49337).contains(&port));
    let mut viewer = Heartbeat::loopback(SocketAddr::new(LOCAL, port));
    let mut row = HeartbeatEntry {
        ip: [0; 64],
        state: 0,
        platform: 0,
        flags: 0,
    };
    row.ip[..9].copy_from_slice(b"127.0.0.1");
    let start = Instant::now();
    let mut states = vec![];
    let mut timestamps = vec![];
    while start.elapsed() < Duration::from_secs(21) {
        // Same cadence as the desktop list, including at the renewal.
        unsafe { ld_heartbeat_poll(&mut viewer, &mut row, 1) };
        if states.last() != Some(&row.state) {
            let t = start.elapsed().as_millis();
            println!(
                "t={t}ms state={} platform={} flags={}",
                row.state, row.platform, row.flags
            );
            timestamps.push(t);
            states.push(row.state);
            if row.state == 2 {
                assert_eq!(row.platform, other);
                assert_eq!(
                    row.flags,
                    if states.len() == 2 {
                        TCP_ONLY | VIEW_ONLY
                    } else {
                        0
                    }
                );
            } else {
                assert_eq!((row.platform, row.flags), (0, 0));
            }
        }
        if states.len() == 4 {
            break;
        }
        std::thread::sleep(Duration::from_millis(700));
    }
    assert_eq!(states, [1, 2, 0, 2]);
    // The second reply after one period must renew the 7-second lease.
    assert!(timestamps[2] - timestamps[1] >= 10_000);
    assert!(timestamps[3] - timestamps[2] <= 4_500);
}

#[test]
#[ignore = "run the paired macOS and Windows processes with scripts/test-heartbeat-pair.sh"]
fn renew_expire_and_restore() {
    let role = std::env::var("LUMA_TEST_PAIR").expect("use scripts/test-heartbeat-pair.sh");
    let own = if cfg!(target_os = "windows") { 2 } else { 1 };
    if role == "listen" {
        serve(own);
    } else {
        observe(role.parse().expect("loopback port"), 3 - own);
    }
}
