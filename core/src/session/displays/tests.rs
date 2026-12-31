use super::*;
fn screens(active: u32) -> DisplayList {
    let mut list = DisplayList {
        count: 2,
        active,
        ..Default::default()
    };
    list.displays[0] = Display {
        id: 15,
        width: 1920,
        height: 1080,
        flags: MAIN,
    };
    list.displays[1] = Display {
        id: 17,
        width: 3840,
        height: 2160,
        flags: VIRTUAL,
    };
    list
}
#[test]
fn capabilities_active_id_and_directory_shape_are_checked() {
    assert_eq!(std::mem::size_of::<DisplayList>(), 268);
    let list = screens(15);
    let bytes = list.wire(29).slice(PREFIX..);
    assert_eq!(DisplayList::decode(bytes.clone()).unwrap(), (29, list));
    for i in 0..bytes.len() {
        assert!(DisplayList::decode(bytes.slice(..i)).is_err());
    }
    let mut invalids = vec![screens(0), screens(18)];
    for row in [
        Display {
            id: 0,
            ..list.displays[1]
        },
        Display {
            id: 15,
            ..list.displays[1]
        },
        Display {
            flags: MAIN,
            ..list.displays[1]
        },
        Display {
            flags: 16,
            ..list.displays[1]
        },
        Display {
            width: 0,
            ..list.displays[1]
        },
        Display {
            height: 65536,
            ..list.displays[1]
        },
    ] {
        let mut bad = list;
        bad.displays[1] = row;
        invalids.push(bad);
    }
    for bad in invalids {
        assert!(!bad.valid());
        assert!(DisplayList::decode(bad.wire(1).slice(PREFIX..)).is_err());
    }
    assert!(!DisplayList { count: 17, ..list }.valid());
    assert!(DisplayList::decode(list.wire(0).slice(PREFIX..)).is_err());
    let mut most = list;
    most.count = 16;
    for (i, d) in most.displays.iter_mut().enumerate().skip(2) {
        *d = Display {
            id: 100 + i as u32,
            width: 5120,
            height: 2880,
            flags: 0,
        };
    }
    let b = most.wire(u32::MAX);
    assert_eq!(b.len(), PREFIX + 268);
    assert_eq!(
        DisplayList::decode(b.slice(PREFIX..)).unwrap(),
        (u32::MAX, most)
    );
}
fn enabled_session(host: bool) -> (Arc<Session>, Channels) {
    let (s, ch) = Session::new(host, Config::default());
    s.active.store(true, Relaxed);
    s.modern.store(true, Relaxed);
    s.displays.enabled.store(true, Release);
    (s, ch)
}

#[test]
fn tcp_mac_can_publish_an_initial_picture_behind_the_display_directory() {
    let (s, mut ch) = Session::new(
        true,
        Config {
            platform: 1,
            max_edge: 3840,
            ..Config::default()
        },
    );
    s.active.store(true, Relaxed);
    s.modern.store(true, Relaxed);
    s.displays.enabled.store(true, Release);
    s.rate.transport.store(2, Relaxed);
    s.rate.limit.store(9, Relaxed);
    for id in [15, 17] {
        assert!(s.publish_displays(screens(id)));
        // Hold the writer so the timing is independent of thread scheduling.
        assert_eq!(s.wants(), 2);
        assert_eq!(s.wants(), 0);
        assert!(s.video(&[0, 0, 1, 5], 3840, 2160, 1, true));
        assert_eq!(ch.video.try_recv().unwrap()[0], DISPLAY_LIST);
        assert_eq!(ch.video.try_recv().unwrap()[0], VIDEO);
        s.confirm_display(s.display_revision());
        s.rate.acked.store(s.rate.sent.load(Relaxed), Relaxed);
    }
    assert_eq!(s.stats().dropped, 0);
}
#[test]
fn same_revision_after_rejoin_acknowledges_a_lost_display_ack() {
    let (h, mut hc) = enabled_session(true);
    let (v, mut vc) = enabled_session(false);
    assert!(h.publish_displays(screens(15)));
    let directory = hc.video.try_recv().unwrap();
    assert!(v.incoming_displays(directory.slice(PREFIX..)).unwrap());
    assert!(v.enter_display(1));
    // Lose the first confirmation immediately before a link interruption.
    assert_eq!(vc.ctrl.try_recv().unwrap(), small(DISPLAY_ACK, 1));
    assert!(h.awaiting_display());
    h.resume_displays();
    v.resume_displays();
    let resumed = hc.video.try_recv().unwrap();
    assert!(!v.incoming_displays(resumed.slice(PREFIX..)).unwrap());
    assert_eq!(vc.ctrl.try_recv().unwrap(), small(DISPLAY_ACK, 1));
    h.confirm_display(1);
    assert!(!h.awaiting_display());
}

#[test]
fn capacity_is_bounded_and_last_topology_wins_without_stealing_a_credit() {
    let (h, mut ch) = enabled_session(true);
    for n in 0..128 {
        let mut list = screens(15);
        list.displays[1].width = 4096 + n;
        assert!(h.publish_displays(list));
    }
    assert_eq!(h.stats().pending, 0);
    assert_eq!(h.display_revision(), 1);
    let mut seen = vec![];
    while let Ok(b) = ch.video.try_recv() {
        assert_eq!(b[0], DISPLAY_LIST);
        seen.push(DisplayList::decode(b.slice(PREFIX..)).unwrap().1.displays[1].width);
        h.flush_directory();
    }
    assert!(seen.len() <= 4);
    assert_eq!(seen.last(), Some(&4223));
}

#[test]
fn stale_selection_or_ack_cannot_change_the_host_capture_or_release_input() {
    let (h, mut ch) = enabled_session(true);
    assert!(h.publish_displays(screens(15)));
    ch.video.try_recv().unwrap();
    assert!(!h.request_display(1, 123));
    assert!(!h.request_display(0, 17));
    assert!(!h.request_display(1, 15));
    assert_eq!(h.take_display(), 0);
    h.confirm_display(1);
    assert!(h.request_display(1, 17));
    assert!(!h.request_display(1, 17));
    h.confirm_display(1);
    assert!(h.awaiting_display());
    assert_eq!(h.take_display(), 17);
    assert_eq!(h.take_display(), 0);
    assert!(h.publish_displays(screens(17)));
    h.confirm_display(1);
    assert!(h.awaiting_display());
    assert!(!h.accepts_display_input(1));
    assert!(!h.request_display(1, 15));
    h.confirm_display(2);
    assert!(!h.awaiting_display());
    assert!(!h.accepts_display_input(1));
    assert!(h.accepts_display_input(2));
}

#[test]
fn only_the_host_can_publish_after_authorized_negotiation() {
    let (host, _ch) = Session::new(true, Config::default());
    let (client, _other) = Session::new(false, Config::default());
    for s in [&host, &client] {
        assert!(!s.supports_displays());
        assert!(!s.publish_displays(screens(15)));
        s.displays.enabled.store(true, Release);
        assert!(!s.supports_displays());
        s.active.store(true, Relaxed);
        assert!(s.supports_displays());
    }
    assert!(!client.publish_displays(screens(15)));
    assert!(!host.publish_displays(screens(32)));
    assert!(host.publish_displays(screens(15)));
    assert!(!host.select_display(17));
    assert!(!client.select_display(17));
    host.done.store(true, Relaxed);
    assert!(!host.supports_displays());
}
#[test]
fn browser_display_packets_are_strict_view_only_safe_and_big_endian() {
    let (h, mut q) = enabled_session(true);
    h.flags.store(VIEW_ONLY, Relaxed);
    assert!(h.publish_displays(screens(15)));
    let packet = q.video.try_recv().unwrap();
    assert_eq!(
        web_directory(&packet),
        [
            b"LDS1".as_slice(),
            &1u32.to_be_bytes(),
            &15u32.to_be_bytes(),
            &2u32.to_be_bytes(),
            &15u32.to_be_bytes(),
            &1920u32.to_be_bytes(),
            &1080u32.to_be_bytes(),
            &MAIN.to_be_bytes(),
            &17u32.to_be_bytes(),
            &3840u32.to_be_bytes(),
            &2160u32.to_be_bytes(),
            &VIRTUAL.to_be_bytes()
        ]
        .concat()
    );
    let ack = [b"LDA1".as_slice(), &1u32.to_be_bytes()].concat();
    let request = [
        b"LDC1".as_slice(),
        &1u32.to_be_bytes(),
        &17u32.to_be_bytes(),
    ]
    .concat();
    assert!(h.awaiting_display());
    assert!(!h.web_display_command(&ack));
    assert!(!h.awaiting_display());
    for i in 0..request.len() {
        assert!(!h.web_display_command(&request[..i]));
    }
    assert!(!h.web_display_command(&[request.as_slice(), &[0]].concat()));
    assert!(!h.web_display_command(
        &[
            b"LDC1".as_slice(),
            &1u32.to_be_bytes(),
            &9999u32.to_be_bytes()
        ]
        .concat()
    ));
    assert_eq!(h.take_display(), 0);
    assert!(h.web_display_command(&request));
    assert_eq!(h.take_display(), 17);
    assert!(h.publish_displays(screens(17)));
    assert!(!h.web_display_command(&ack));
    assert!(h.awaiting_display());
    assert!(!h.web_display_command(&[b"LDA1".as_slice(), &2u32.to_be_bytes()].concat()));
    assert!(!h.awaiting_display());
    assert!(h.feature(VIEW_ONLY));
    assert!(h.media.lock().unwrap().try_recv().is_err());
}

#[tokio::test]
async fn display_packet_roles_and_declared_sizes_are_enforced_before_body_read() {
    for (tag, host, len) in [
        (DISPLAY_LIST, true, 28u32),
        (DISPLAY_LIST, false, 0),
        (DISPLAY_LIST, false, 27),
        (DISPLAY_LIST, false, 29),
        (DISPLAY_LIST, false, 284),
        (DISPLAY_SELECT, false, 8),
        (DISPLAY_SELECT, true, 4),
        (DISPLAY_ACK, false, 4),
        (DISPLAY_ACK, true, 12),
    ] {
        let (mut client, mut server) = tokio::io::duplex(16);
        client.write_u8(tag).await.unwrap();
        client.write_u32(len).await.unwrap();
        let result = timeout(Duration::from_millis(250), read(&mut server, host)).await;
        assert!(result.unwrap().is_err());
    }
}

#[test]
fn display_updates_only_reset_stream_when_active_pixels_or_id_change() {
    let (h, mut ch) = enabled_session(true);
    let initial = screens(15);
    assert!(h.publish_displays(initial));
    ch.video.try_recv().unwrap();
    h.confirm_display(1);
    assert!(h.publish_displays(initial));
    assert!(ch.video.try_recv().is_err());
    let mut next = initial;
    next.displays[0].flags |= NEEDS_DRIVER;
    assert!(h.publish_displays(next));
    assert_eq!(h.display_revision(), 1);
    assert!(!h.awaiting_display());
    next.displays[0].width = 2560;
    next.displays[0].height = 1440;
    assert!(h.publish_displays(next));
    assert_eq!(h.display_revision(), 2);
    assert!(h.awaiting_display());
    assert!(!h.accepts_display_input(1));
    h.confirm_display(2);
    assert!(h.accepts_display_input(2));
    assert!(h.request_display(2, 17));
    // The target was removed between selecting it and the next capture poll.
    next.count = 1;
    assert!(h.publish_displays(next));
    assert_eq!(h.take_display(), 0);
    assert_eq!(h.display_revision(), 3);
    assert_eq!(h.displays().pending, 0);
    assert_eq!(h.displays().active, 15);
}
