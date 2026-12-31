//! Session tests only use synthetic input on authenticated loopback.
use super::*;
use crate::keyboard::{RAW_KEY, SWITCH_APP};
fn key(x: i32, y: i32) -> Input {
    Input { kind: 5, x, y }
}
const CFG: Config = Config {
    platform: 2,
    max_edge: 1280,
    fps: 60,
    mbps: 20,
    codec: 1,
    flags: MAP,
};

fn windows_viewer(flags: u32) -> Arc<Session> {
    let (v, _) = Session::new(false, CFG);
    v.active.store(true, Relaxed);
    v.modern.store(true, Relaxed);
    v.to_platform.store(1, Relaxed);
    v.flags.store(flags | MAP, Relaxed);
    v
}

fn chord(modifier: i32, usage: i32) -> [Input; 4] {
    [
        key(modifier, 1),
        key(usage, 1),
        key(usage, 0),
        key(modifier, 0),
    ]
}

async fn queued(v: &Session) -> Vec<Input> {
    let end = Input {
        kind: RESET,
        x: 0,
        y: 0,
    };
    v.keys.push(end);
    let mut events = Vec::new();
    loop {
        let packet = v.keys.next(false).await;
        let (_, event) = Input::decode(packet.slice(PREFIX..)).unwrap();
        if event == end {
            return events;
        }
        events.push(event);
    }
}

#[tokio::test]
async fn windows_paste_before_the_native_clipboard_poll() {
    let v = windows_viewer(CLIP);
    v.observe_clipboard(78, false);
    // A new Windows copy happened but the clipboard thread hasn't polled yet.
    for i in chord(224, 25) {
        v.input_at(i, Some(79));
    }
    assert_eq!(queued(&v).await, [key(227, 1), key(227, 0)]);
    v.clipboard.preparing(false);
    assert!(v
        .clipboard
        .publish(crate::exchange::TEXT, "新的测试内容".as_bytes()));
    v.observe_clipboard(79, true);
    assert!(queued(&v).await.is_empty());
    v.clipboard.next(1).await;
    assert!(v.clipboard.completed(1, true));
    assert!(v.send_paste());
    assert_eq!(queued(&v).await, chord(227, 25));
    assert!(!v.send_paste());
    // No delay for the same version and a subsequent paste.
    for i in chord(228, 25) {
        v.input_at(i, Some(79));
    }
    assert_eq!(queued(&v).await, chord(231, 25));
}

#[tokio::test]
async fn windows_paste_while_mirroring_a_mac_copy_keeps_the_remote_shortcut() {
    let v = windows_viewer(CLIP);
    // One Windows write updates several formats under the same OpenClipboard lock.
    // Ctrl+V may be pressed between placing the text and the private marker.
    for (start, pressed, end) in [(40, 42, 44), (u32::MAX - 1, 0, 2), (60, 64, 64)] {
        v.observe_clipboard(start, false);
        for i in chord(224, 25) {
            v.input_at(i, Some(pressed));
        }
        assert_eq!(queued(&v).await, [key(227, 1), key(227, 0)]);
        v.copy_finished(1, true);
        v.observe_mirrored_clipboard(start, end);
        assert_eq!(queued(&v).await, chord(227, 25));
        v.observe_mirrored_clipboard(start, end);
        assert!(queued(&v).await.is_empty());
    }
}

#[tokio::test]
async fn windows_peer_write_does_not_replay_a_paste_from_an_older_copy_or_focus() {
    for reset in [false, true] {
        let v = windows_viewer(CLIP);
        v.observe_clipboard(10, false);
        for i in chord(224, 25) {
            v.input_at(i, Some(if reset { 14 } else { 11 }));
        }
        let _ = queued(&v).await;
        if reset {
            v.input(Input {
                kind: RESET,
                x: 0,
                y: 0,
            });
            let _ = queued(&v).await;
        }
        v.copy_finished(1, true);
        v.observe_mirrored_clipboard(12, 16);
        assert!(queued(&v).await.is_empty());
    }
}

#[tokio::test]
async fn windows_pending_clipboard_paste_is_bound_to_the_same_copy_and_focus() {
    for case in 0..6 {
        let v = windows_viewer(CLIP);
        v.observe_clipboard(111, false);
        for i in chord(224, 25) {
            v.input_at(i, Some(112));
        }
        assert_eq!(queued(&v).await, [key(227, 1), key(227, 0)]);
        match case {
            0 => v.input(Input {
                kind: RESET,
                x: 0,
                y: 0,
            }),
            1 => v.input(key(4, 1)),
            2 => v.clipboard.reset_transport(),
            3 => v.displays.blocked.store(true, Relaxed),
            _ => (),
        }
        v.clipboard.preparing(false);
        assert!(v.clipboard.publish(crate::exchange::TEXT, b"text"));
        v.observe_clipboard(if case == 4 { 113 } else { 112 }, case != 5);
        v.clipboard.next(1).await;
        assert!(!v.clipboard.completed(1, true));
        assert!(!v.send_paste());
        assert!(!queued(&v).await.iter().any(|i| i.x == 25));
    }
}

#[tokio::test]
async fn windows_copy_paste_always_reaches_mac_when_no_local_copy_is_pending() {
    for flags in [0, CLIP, CLIP | FILES] {
        let v = windows_viewer(flags);
        for (ctrl, cmd) in [(224, 227), (228, 231)] {
            for usage in [6, 25] {
                for i in chord(ctrl, usage) {
                    v.input(i);
                }
                assert_eq!(queued(&v).await, chord(cmd, usage));
            }
            // Holding Ctrl across both shortcuts is common in text editors.
            for i in [
                key(ctrl, 1),
                key(6, 1),
                key(6, 0),
                key(25, 1),
                key(25, 0),
                key(ctrl, 0),
            ] {
                v.input(i);
            }
            assert_eq!(
                queued(&v).await,
                [
                    key(cmd, 1),
                    key(6, 1),
                    key(6, 0),
                    key(25, 1),
                    key(25, 0),
                    key(cmd, 0)
                ]
            );
        }
    }
}

#[tokio::test]
async fn windows_copy_paste_targets_the_latest_written_clipboard() {
    for accepted in [false, true] {
        let v = windows_viewer(CLIP);
        assert!(v.clipboard.publish(crate::exchange::TEXT, b"from Windows"));
        v.clipboard.next(1).await;
        // The Mac copies newer content while the previous write is unconfirmed.
        for i in chord(228, 6) {
            v.input(i);
        }
        assert_eq!(queued(&v).await, chord(231, 6));
        v.copy_finished(42, accepted);
        for i in chord(224, 25) {
            v.input(i);
        }
        if accepted {
            assert_eq!(queued(&v).await, chord(227, 25));
            assert!(!v.clipboard.completed(1, true));
            assert!(!v.send_paste());
            assert_eq!(v.clipboard.status(), 2, "retain the native write result");
        } else {
            assert_eq!(queued(&v).await, [key(227, 1), key(227, 0)]);
            assert!(v.clipboard.completed(1, true));
            assert!(v.send_paste());
            assert_eq!(queued(&v).await, chord(227, 25));
            assert!(!v.send_paste());
        }
    }
}

#[tokio::test]
async fn windows_copy_paste_cancels_a_deferred_paste_when_mac_copy_replaces_it() {
    let v = windows_viewer(CLIP);
    assert!(v.clipboard.publish(crate::exchange::TEXT, b"older"));
    v.clipboard.next(1).await;
    for i in chord(228, 25) {
        v.input(i);
    }
    assert_eq!(queued(&v).await, [key(231, 1), key(231, 0)]);
    v.copy_finished(42, true);
    assert!(!v.clipboard.completed(1, false));
    assert_eq!(
        v.clipboard.status(),
        3,
        "show the superseded write as skipped"
    );
    assert!(!v.send_paste());
}

#[tokio::test]
async fn ime_and_shortcuts_cross_the_authenticated_transport() {
    timeout(Duration::from_secs(12), async {
        for platform in [1, 2] {
            let host_cfg = Config { platform, ..CFG };
            let (mut h, hc) = Session::new(true, host_cfg);
            Arc::get_mut(&mut h).unwrap().bind_ip = Some(std::net::Ipv4Addr::LOCALHOST.into());
            let (v, vc) = Session::new(
                false,
                Config {
                    platform: 3 - platform,
                    ..CFG
                },
            );
            let address = port();
            let host = tokio::spawn({
                let h = h.clone();
                async move { h.run(String::new(), address, "57392468".into(), hc).await }
            });
            event(&h, READY).await;
            let viewer = tokio::spawn({
                let v = v.clone();
                async move {
                    v.run(
                        format!("127.0.0.1:{address}"),
                        port(),
                        "57392468".into(),
                        vc,
                    )
                    .await
                }
            });
            event(&h, APPROVE).await;
            h.approved.notify_one();
            tokio::join!(event(&v, LIVE), event(&h, LIVE));
            let input = Input {
                kind: IME,
                x: 0,
                y: 0,
            };
            v.input(input);
            v.input(Input {
                kind: SWITCH_APP,
                ..input
            });
            v.input(Input {
                kind: RAW_KEY,
                x: 224,
                y: 1,
            });
            v.input(Input {
                kind: RAW_KEY,
                x: 224,
                y: 0,
            });
            v.input(Input {
                kind: RESET,
                ..input
            });
            let modifier = if platform == 1 { 227 } else { 226 };
            for expected in [
                input,
                key(modifier, 1),
                key(43, 1),
                key(43, 0),
                key(modifier, 0),
                key(224, 1),
                key(224, 0),
                Input {
                    kind: RESET,
                    ..input
                },
            ] {
                loop {
                    if let Ok(Media::Input(got)) = h.media.lock().unwrap().try_recv() {
                        h.space.notify_one();
                        assert_eq!(got, expected);
                        break;
                    }
                    sleep(Duration::from_millis(3)).await;
                }
            }
            v.cancel.notify_one();
            viewer.await.unwrap().unwrap();
            host.await.unwrap().unwrap();
        }
    })
    .await
    .expect("keyboard handoff over both directions");
}
#[tokio::test]
async fn read_only_session_cannot_switch_ime_or_send_synthetic_input() {
    let (v, _) = Session::new(false, CFG);
    v.active.store(true, Relaxed);
    v.modern.store(true, Relaxed);
    v.flags.store(MAP | VIEW_ONLY | CLIP | FILES, Relaxed);
    for input in [
        key(224, 1),
        Input {
            kind: IME,
            x: 0,
            y: 0,
        },
        Input {
            kind: SWITCH_APP,
            x: 0,
            y: 0,
        },
        Input {
            kind: RAW_KEY,
            x: 224,
            y: 1,
        },
    ] {
        v.input(input);
    }
    assert!(!v.send_paste());
    assert!(timeout(Duration::from_millis(5), v.keys.next(true))
        .await
        .is_err());
    assert!(!Input {
        kind: RAW_KEY,
        x: 224,
        y: 1
    }
    .valid());
    assert!(!Input {
        kind: SWITCH_APP,
        x: 0,
        y: 0
    }
    .valid());
    assert!(!Input {
        kind: IME,
        x: 10,
        y: 3
    }
    .valid());
}
#[test]
fn delayed_paste_is_refused_when_busy_or_the_session_is_inactive() {
    let (v, _) = Session::new(false, CFG);
    v.to_platform.store(1, Relaxed);
    assert!(!v.send_paste());
    v.active.store(true, Relaxed);
    assert!(!v.send_paste());
    v.flags.store(MAP | CLIP | FILES, Relaxed);
    assert!(!v.send_paste(), "no matching file delivery");
    v.input(key(225, 1));
    assert!(!v.send_paste());
    v.input(key(225, 0));
    assert!(!v.send_paste());
    v.recovering.store(true, Relaxed);
    assert!(!v.send_paste());
}
