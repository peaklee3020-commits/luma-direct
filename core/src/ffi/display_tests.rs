//! All fixtures are in-memory handles or an approved synthetic pair bound
//! to ephemeral loopback sockets. No monitor, desktop or OS input is used.
use super::*;
use crate::session::displays::Display;
use std::net::{Ipv4Addr, SocketAddr, TcpListener, UdpSocket};
use tokio::time::{sleep, timeout};

const MAIN: u32 = 0xf001_002a;
const AUX: u32 = 19;
const POSITION: Input = Input {
    kind: MOVE,
    x: 40736,
    y: 11737,
};

fn monitors(active: u32) -> DisplayList {
    let mut list = DisplayList {
        count: 2,
        active,
        ..Default::default()
    };
    list.displays[0] = Display {
        id: MAIN,
        width: 2560,
        height: 1440,
        flags: 1,
    };
    list.displays[1] = Display {
        id: AUX,
        width: 2560,
        height: 1440,
        flags: 2,
    };
    list
}
fn publish(host: &Handle, listing: DisplayList) {
    assert_eq!(unsafe { ld_publish_displays(Some(host), &listing) }, 1);
}
fn poll(h: &Handle) -> Option<(Input, u8)> {
    let mut m = NativeMedia {
        data: ptr::null(),
        len: 0,
        width: 0,
        height: 0,
        codec: 0,
        key: 0,
        input: Input::default(),
        input_revision: 0,
        private_data: ptr::null_mut(),
        upload: Default::default(),
    };
    if ld_receive_video(h, &mut m, 0, 1) == 0 {
        return None;
    }
    if m.input.kind == MOVE {
        assert_ne!(m.input_revision, 0);
        assert_eq!(m.input_revision, ld_display_revision(Some(h)));
    }
    let marker = if m.len != 0 {
        assert_eq!(
            (m.codec, m.width, m.height, m.key, m.len),
            (1, 2560, 1440, 1, 6)
        );
        unsafe { *m.data.add(5) }
    } else {
        0
    };
    unsafe {
        ld_release(&mut m);
    }
    Some((m.input, marker))
}
async fn until(mut f: impl FnMut() -> bool) {
    while !f() {
        sleep(Duration::from_millis(2)).await;
    }
}
async fn event(h: &Handle, kind: u32) {
    until(|| {
        h.state
            .events
            .lock()
            .unwrap()
            .try_iter()
            .any(|e| e.kind == kind)
    })
    .await;
}
fn idle_port() -> u16 {
    for _ in 0..32 {
        let tcp = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let target = tcp.local_addr().unwrap();
        if UdpSocket::bind(target).is_ok() {
            return target.port();
        }
    }
    panic!("no free loopback socket");
}
fn handle(state: Arc<Session>) -> Handle {
    Handle {
        state,
        worker: None,
        stopping: false.into(),
    }
}
fn frame(host: &Handle, marker: u8) {
    assert!(host
        .state
        .video(&[0, 0, 0, 1, 0x65, marker], 2560, 1440, 1, true));
}
async fn consume(viewer: &Handle, want: u8) {
    until(|| match poll(viewer) {
        None => false,
        Some((_, got)) => {
            assert_eq!(got, want, "old-screen frame crossed the boundary");
            true
        }
    })
    .await;
}
async fn exercise(tcp: bool, view_only: bool) {
    let config = Config {
        platform: 1,
        max_edge: 2560,
        fps: 60,
        mbps: 64,
        codec: 1,
        flags: if view_only { VIEW_ONLY } else { 0 },
    };
    let (mut service, channel) = Session::new(true, config);
    Arc::get_mut(&mut service).unwrap().bind_ip = Some(Ipv4Addr::LOCALHOST.into());
    let (controller, receiver) = Session::new(
        false,
        Config {
            platform: 2,
            flags: if tcp { TCP_ONLY } else { 0 },
            ..config
        },
    );
    let (host, viewer) = (handle(service.clone()), handle(controller.clone()));
    let target = SocketAddr::from((Ipv4Addr::LOCALHOST, idle_port()));
    let incoming = tokio::spawn(async move {
        service
            .run(String::new(), target.port(), "42865371".into(), channel)
            .await
    });
    event(&host, READY).await;
    let outgoing = tokio::spawn(async move {
        controller
            .run(target.to_string(), 0, "42865371".into(), receiver)
            .await
    });
    event(&host, APPROVE).await;
    assert_eq!(ld_supports_displays(Some(&host)), 0);
    assert_eq!(
        unsafe { ld_publish_displays(Some(&host), &monitors(MAIN)) },
        0
    );
    ld_approve(&host);
    tokio::join!(event(&host, LIVE), event(&viewer, LIVE));
    for h in [&host, &viewer] {
        assert_eq!(ld_supports_displays(Some(h)), 1);
        assert_eq!(ld_stats(h).transport, if tcp { 2 } else { 1 });
        assert_eq!(ld_display_revision(Some(h)), 0);
    }
    let (h, v) = (Some(&host), Some(&viewer));
    let mut list = monitors(MAIN);
    list.pending = AUX;
    list.displays[10] = list.displays[1];
    publish(&host, list);
    assert_eq!(ld_displays(h), monitors(MAIN));
    assert_eq!(ld_take_display(h), 0);
    assert_eq!(ld_wants_frame(&host), 2);
    frame(&host, 0x91);
    consume(&viewer, 0x91).await;
    until(|| !host.state.awaiting_display()).await;
    assert_eq!(ld_display_revision(v), 1);
    assert_eq!(ld_displays(v), monitors(MAIN));
    assert_eq!(ld_select_display(v, MAIN), 1);
    assert_eq!(ld_select_display(v, 0), 0);
    assert_eq!(ld_select_display(v, 9999), 0);
    assert_eq!(ld_select_display(h, AUX), 0);

    // A directory-only update must not restart the stream or release keys.
    let mut added = monitors(MAIN);
    added.count = 3;
    added.displays[2] = Display {
        id: 25,
        width: 5120,
        height: 2880,
        flags: 0,
    };
    publish(&host, added);
    until(|| ld_displays(v) == added).await;
    assert_eq!(ld_display_revision(v), 1);
    assert_eq!(ld_wants_frame(&host), 1);
    viewer.state.input(POSITION);
    if !view_only {
        until(|| poll(&host) == Some((POSITION, 0))).await;
    }

    // The old IDR is deliberately held in the viewer queue. The new screen
    // has exactly the same dimensions and must still start a new chain.
    frame(&host, 0x92);
    assert_eq!(ld_select_display(v, AUX), 1);
    assert_eq!(ld_select_display(v, AUX), 1);
    assert_eq!(ld_select_display(v, 25), 0);
    assert_eq!(ld_displays(v).pending, AUX);
    viewer.state.input(Input {
        kind: 3,
        x: 1,
        y: 1,
    });
    until(|| ld_take_display(h) == AUX).await;
    assert_eq!(ld_take_display(h), 0);
    assert_eq!(ld_wants_frame(&host), 0);
    assert!(!host.state.video(&[0, 0, 1, 0x65], 2560, 1440, 1, true));
    if !view_only {
        until(|| poll(&host).is_some_and(|(i, _)| i.kind == RESET)).await;
    }
    publish(&host, monitors(AUX));
    assert_eq!(ld_wants_frame(&host), 2);
    assert!(!host.state.video(&[0, 0, 1, 0x41], 2560, 1440, 1, false));
    frame(&host, 0xa0);
    assert_eq!(ld_displays(v).active, MAIN);
    assert_eq!(ld_display_revision(v), 1);
    consume(&viewer, 0xa0).await;
    assert_eq!(ld_displays(v), monitors(AUX));
    assert_eq!(ld_display_revision(v), 2);
    until(|| !host.state.awaiting_display() && ld_stats(&host).pending == 0).await;
    viewer.state.input(POSITION);
    if view_only {
        sleep(Duration::from_millis(40)).await;
        assert_eq!(poll(&host), None);
    } else {
        until(|| {
            poll(&host).is_some_and(|(i, _)| {
                assert_eq!(i, POSITION);
                true
            })
        })
        .await;
    }

    // A refused request republishes the actual target and allows a retry.
    assert_eq!(ld_select_display(v, MAIN), 1);
    until(|| ld_take_display(h) == MAIN).await;
    publish(&host, monitors(AUX));
    frame(&host, 0xa1);
    consume(&viewer, 0xa1).await;
    assert_eq!(ld_displays(v), monitors(AUX));
    assert_eq!(ld_display_revision(v), 3);
    until(|| !host.state.awaiting_display()).await;
    assert_eq!(ld_select_display(v, MAIN), 1);
    until(|| ld_take_display(h) == MAIN).await;
    publish(&host, monitors(MAIN));
    frame(&host, 0xb2);
    consume(&viewer, 0xb2).await;
    assert_eq!(ld_displays(v), monitors(MAIN));
    until(|| !host.state.awaiting_display() && ld_stats(&host).pending == 0).await;
    assert_eq!(ld_stats(&host).rejoins, 0);
    viewer.state.cancel.notify_one();
    outgoing.await.unwrap().unwrap();
    incoming.await.unwrap().unwrap();
}
#[tokio::test]
async fn same_size_display_switch_read_only_quic() {
    timeout(Duration::from_secs(8), exercise(false, true))
        .await
        .unwrap();
}
#[tokio::test]
async fn same_size_display_switch_interactive_tls() {
    timeout(Duration::from_secs(8), exercise(true, false))
        .await
        .unwrap();
}
#[test]
fn display_ffi_rejects_null_and_oversized_snapshots() {
    let (state, _) = Session::new(true, Config::default());
    let h = handle(state);
    assert_eq!(ld_displays(None), DisplayList::default());
    assert_eq!(ld_display_revision(None), 0);
    assert_eq!(ld_take_display(None), 0);
    assert_eq!(ld_select_display(None, MAIN), 0);
    assert_eq!(unsafe { ld_publish_displays(Some(&h), ptr::null()) }, 0);
    assert_eq!(unsafe { ld_publish_displays(None, &monitors(MAIN)) }, 0);
    let huge = DisplayList {
        count: u32::MAX,
        ..monitors(MAIN)
    };
    assert_eq!(unsafe { ld_publish_displays(Some(&h), &huge) }, 0);
}
