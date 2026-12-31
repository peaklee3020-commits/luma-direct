use super::*;
use crate::protocol::PREFIX;
use std::{fs, path::Path};
use tokio::time::{sleep, timeout};

struct Scratch(PathBuf);
impl Scratch {
    fn new() -> Self {
        let p =
            std::env::temp_dir().join(format!("ld-xfer-fixture-{:08x}", storage::token().unwrap()));
        fs::create_dir(&p).unwrap();
        Self(p)
    }
}
impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

async fn relay(from: &Files, to: &Files, allow_content: bool) -> bool {
    let Ok(b) = timeout(Duration::from_millis(3), from.next(100000, 0)).await else {
        return false;
    };
    assert_eq!(b[0], FILE_PACKET);
    if !allow_content {
        assert!(matches!(b[PREFIX], OFFER | CANCEL | REQUEST | PUSH));
    }
    to.receive(b.slice(PREFIX..)).unwrap();
    true
}

async fn pump(a: &Files, b: &Files, target: &Files, state: u32, content: bool) {
    let ok = timeout(Duration::from_secs(9), async {
        loop {
            if target.info().state == state {
                return;
            }
            relay(a, b, content).await;
            relay(b, a, content).await;
        }
    })
    .await;
    assert!(
        ok.is_ok(),
        "expected state {state}, got {} / {}",
        a.info().state,
        b.info().state
    );
}

async fn delivered(a: &Files, b: &Files) -> CopyItem {
    timeout(Duration::from_secs(8), async {
        loop {
            relay(a, b, true).await;
            relay(b, a, true).await;
            if let Some(item) = b.delivery() {
                return item;
            }
        }
    })
    .await
    .unwrap()
}

#[tokio::test]
async fn offered_files_stay_local_until_accepted_then_move_in_both_directions() {
    let temp = Scratch::new();
    let x = temp.0.join("x");
    let y = temp.0.join("y");
    let input = temp.0.join("新建文件夹");
    fs::create_dir_all(input.join("child/empty")).unwrap();
    fs::write(input.join("child/text.txt"), "文本 🎯").unwrap();
    let png = temp.0.join("图像.bin");
    let content: Vec<u8> = (0..358_000).map(|i| (i % 239) as u8).collect();
    fs::write(&png, &content).unwrap();
    let a = Files::default();
    let b = Files::default();
    let _aa = a.activate(true, false).unwrap();
    let _bb = b.activate(true, true).unwrap();
    a.root(x.clone());
    b.root(y.clone());
    for (src, dst, target) in [(&a, &b, &y), (&b, &a, &x)] {
        assert!(src.prepare(vec![input.clone(), png.clone()]));
        pump(src, dst, dst, AVAILABLE, false).await;
        assert_eq!(src.info().state, OFFERED);
        assert_eq!(src.info().entries, 5);
        assert_eq!(
            dst.info().total_bytes,
            content.len() as u64 + "文本 🎯".len() as u64
        );
        assert!(!relay(src, dst, false).await);
        assert!(!target.exists());
        assert!(dst.accept());
        let item = delivered(src, dst).await;
        let paths: Vec<_> = std::str::from_utf8(&item.data)
            .unwrap()
            .split_terminator('\0')
            .map(Path::new)
            .collect();
        assert_eq!(paths.len(), 2);
        assert!(paths[0].starts_with(target));
        assert!(paths[0].join("child/empty").is_dir());
        assert_eq!(
            fs::read_to_string(paths[0].join("child/text.txt")).unwrap(),
            "文本 🎯"
        );
        assert_eq!(fs::read(paths[1]).unwrap(), content);
        assert_eq!(src.info().state, SENDING, "native write must be confirmed");
        assert!(!dst.cancel(), "committed files cannot be canceled");
        dst.written(item.serial, true);
        pump(src, dst, src, SENT, true).await;
        assert_eq!(src.info().done_bytes, src.info().total_bytes);
        assert_eq!(dst.info().state, RECEIVED);
    }
}

#[tokio::test]
async fn changed_clipboard_supersedes_pending_paste_but_keeps_the_transfer() {
    let temp = Scratch::new();
    let file = temp.0.join("data");
    fs::write(&file, b"visible").unwrap();
    let src = Files::default();
    let dst = Files::default();
    let _send = src.activate(true, false).unwrap();
    let _recv = dst.activate(true, true).unwrap();
    dst.root(temp.0.join("receiver"));
    assert!(src.prepare(vec![file]));
    assert!(src.push(true));
    pump(&src, &dst, &src, SENDING, true).await;
    src.changed();
    assert!(
        !src.push(true),
        "a new copy must not paste the previous files"
    );
    // A more recent clip traveled on a faster, separate stream. Completing
    // the file must keep those newer clipboard contents at the destination.
    timeout(Duration::from_secs(3), async {
        while src.info().state != SUPERSEDED {
            relay(&src, &dst, true).await;
            relay(&dst, &src, true).await;
            assert!(dst.delivery().is_none(), "overwrote a newer clipboard");
        }
    })
    .await
    .unwrap();
    assert_eq!(dst.info().state, SAVED);
    let inbox = temp.0.join("receiver/Luma Direct");
    let received = fs::read_dir(inbox).unwrap().next().unwrap().unwrap().path();
    assert_eq!(fs::read(received.join("Files/data")).unwrap(), b"visible");
    assert!(!src.consume_paste());
}

#[tokio::test]
async fn tampered_content_never_reaches_a_completed_file_or_the_clipboard() {
    let temp = Scratch::new();
    let file = temp.0.join("data");
    fs::write(&file, b"visible").unwrap();
    let src = Files::default();
    let dst = Files::default();
    let _send = src.activate(true, false).unwrap();
    let _recv = dst.activate(true, true).unwrap();
    let root = temp.0.join("receiver");
    dst.root(root.clone());
    assert!(src.prepare(vec![file]));
    pump(&src, &dst, &dst, AVAILABLE, false).await;
    assert!(dst.accept());
    timeout(Duration::from_secs(2), async {
        while !relay(&dst, &src, false).await {}
        loop {
            let b = src.next(100000, 0).await;
            if b[PREFIX] == DATA {
                let mut damaged = b.slice(PREFIX..).to_vec();
                *damaged.last_mut().unwrap() ^= 1;
                dst.receive(damaged.into()).unwrap();
                break;
            }
            dst.receive(b.slice(PREFIX..)).unwrap();
        }
    })
    .await
    .unwrap();
    pump(&src, &dst, &src, FAILED, true).await;
    assert_eq!(dst.info().state, FAILED);
    assert!(dst.delivery().is_none());
    assert!(fs::read_dir(root.join("Luma Direct"))
        .unwrap()
        .next()
        .is_none());
}

#[tokio::test]
async fn partial_download_cancels_and_runtime_drop_erases_staging() {
    let temp = Scratch::new();
    let file = temp.0.join("data");
    fs::write(&file, vec![7; 1_000_000]).unwrap();
    for stop in [false, true] {
        let src = Files::default();
        let _guard = src.activate(true, false).unwrap();
        let dst = Files::default();
        let exit = dst.activate(true, true).unwrap();
        let root = temp.0.join("receiver");
        dst.root(root.clone());
        assert!(src.prepare(vec![file.clone()]));
        pump(&src, &dst, &dst, AVAILABLE, false).await;
        assert!(src.send());
        pump(&src, &dst, &dst, RECEIVING, true).await;
        for _ in 0..5 {
            relay(&src, &dst, true).await;
        }
        assert!(dst.info().done_bytes < 1_000_000);
        if !stop {
            assert!(dst.cancel());
            pump(&src, &dst, &src, CANCELED, true).await;
        }
        drop(exit);
        timeout(Duration::from_secs(3), async {
            while fs::read_dir(root.join("Luma Direct"))
                .unwrap()
                .next()
                .is_some()
            {
                sleep(Duration::from_millis(8)).await;
            }
        })
        .await
        .expect("incomplete file survived shutdown");
        assert!(dst.delivery().is_none());
    }
}
#[tokio::test]
async fn disabled_lane_rejects_local_offers_and_unsolicited_peer_data() {
    let files = Files::default();
    let _deny = files.activate(false, true).unwrap();
    assert!(!files.prepare(vec![PathBuf::from("/example")]));
    assert!(!files.send() && !files.accept() && !files.cancel());
    assert!(files
        .receive(Bytes::from_static(&[ENTRY, 1, 2, 3, 4]))
        .is_err());
    assert_eq!(files.info().state, IDLE);
}

async fn on_link(tcp: u32, files: bool) {
    use crate::protocol::*;
    fn port() -> u16 {
        std::net::TcpListener::bind("127.0.0.1:0")
            .unwrap()
            .local_addr()
            .unwrap()
            .port()
    }
    async fn event(s: &Session, kind: u32) {
        loop {
            while let Ok(e) = s.events.lock().unwrap().try_recv() {
                assert_ne!(e.kind, END, "{}", e.text);
                if e.kind == kind {
                    return;
                }
            }
            sleep(Duration::from_millis(4)).await;
        }
    }
    async fn copy(s: &Session) -> CopyItem {
        loop {
            if let Some(item) = s.clipboard.incoming.lock().unwrap().take() {
                return item;
            }
            sleep(Duration::from_millis(3)).await;
        }
    }
    async fn paste_on_mac(v: &Session, h: &Session) {
        for (x, y) in [(228, 1), (25, 1), (25, 0), (228, 0)] {
            v.input(Input { kind: 5, x, y });
        }
        for (x, y) in [(231, 1), (25, 1), (25, 0), (231, 0)] {
            loop {
                if let Ok(Media::Input(i)) = h.media.lock().unwrap().try_recv() {
                    h.space.notify_one();
                    assert_eq!(i, Input { kind: 5, x, y });
                    break;
                }
                sleep(Duration::from_millis(3)).await;
            }
        }
    }
    let cfg = Config {
        platform: 1,
        max_edge: 1920,
        fps: 60,
        mbps: 40,
        codec: 1,
        flags: CLIP | MAP | tcp | if files { FILES } else { 0 },
    };
    let (mut h, hc) = Session::new(true, cfg);
    Arc::get_mut(&mut h).unwrap().bind_ip = Some(std::net::Ipv4Addr::LOCALHOST.into());
    let (v, vc) = Session::new(false, Config { platform: 2, ..cfg });
    let temp = Scratch::new();
    let bytes = vec![7; 115_000];
    let file = temp.0.join("Mac复制到Windows再复制回来 🎯.bin");
    fs::write(&file, &bytes).unwrap();
    h.files.root(temp.0.join("mac"));
    v.files.root(temp.0.join("windows"));
    let p = port();
    let q = port();
    let screen = h.run(String::new(), p, "52910428".into(), hc);
    let ready = Notify::new();
    let viewer = async {
        ready.notified().await;
        v.run(format!("127.0.0.1:{p}"), q, "52910428".into(), vc)
            .await
    };
    let test = async {
        event(&h, READY).await;
        ready.notify_one();
        event(&h, APPROVE).await;
        h.approved.notify_one();
        tokio::join!(event(&h, LIVE), event(&v, LIVE));
        assert_eq!(h.feature(FILES) && v.feature(FILES), files);
        if files {
            assert!(v
                .clipboard
                .publish(crate::exchange::TEXT, b"older Windows text"));
            let stale = copy(&h).await;
            assert!(h.files.prepare(vec![file.clone()]));
            while v.files.info().state != AVAILABLE {
                sleep(Duration::from_millis(4)).await;
            }
            assert!(v.files.accept());
            let item = loop {
                if let Some(item) = v.files.delivery() {
                    break item;
                }
                sleep(Duration::from_millis(4)).await;
            };
            assert_eq!(
                fs::read(
                    std::str::from_utf8(&item.data)
                        .unwrap()
                        .trim_end_matches('\0')
                )
                .unwrap(),
                bytes
            );
            v.file_finished(item.serial, true);
            paste_on_mac(&v, &h).await;
            h.copy_finished(stale.serial, false);
            while h.files.info().state != SENT {
                sleep(Duration::from_millis(4)).await;
            }
            for cancel in [false, true] {
                assert!(v.files.prepare(vec![file.clone()]));
                for (x, y) in [(224, 1), (25, 1), (25, 0), (224, 0)] {
                    v.input(Input { kind: 5, x, y });
                }
                let remote = loop {
                    assert!(
                        !h.media
                            .lock()
                            .unwrap()
                            .try_iter()
                            .any(|m| matches!(m,Media::Input(i) if i.x==25)),
                        "paste preceded file"
                    );
                    if let Some(item) = h.files.delivery() {
                        break item;
                    }
                    sleep(Duration::from_millis(3)).await;
                };
                if cancel {
                    v.input(Input {
                        kind: RESET,
                        x: 0,
                        y: 0,
                    });
                }
                h.files.written(remote.serial, true);
                while v.files.info().state != SENT {
                    sleep(Duration::from_millis(4)).await;
                }
                sleep(Duration::from_millis(110)).await;
                let pasted = h
                    .media
                    .lock()
                    .unwrap()
                    .try_iter()
                    .filter(|m| matches!(m,Media::Input(i) if i.kind==5 && i.x==25 && i.y==1))
                    .count();
                assert_eq!(pasted, usize::from(!cancel));
            }
            // A freshly applied Mac clipboard supersedes a Windows file offer.
            // Ctrl+V must not push the previous file instead of pasting text.
            assert!(v.files.prepare(vec![file.clone()]));
            while h.files.info().state != AVAILABLE {
                sleep(Duration::from_millis(4)).await;
            }
            assert!(h.clipboard.publish(crate::exchange::TEXT, b"new Mac text"));
            let item = copy(&v).await;
            v.copy_finished(item.serial, true);
            paste_on_mac(&v, &h).await;
        }
        for (written, blur) in [(true, false), (false, false), (true, true)] {
            let text = vec![b'R'; 128 * 1024];
            assert!(v.clipboard.publish(crate::exchange::TEXT, &text));
            for (x, y) in [(224, 1), (25, 1), (25, 0), (224, 0)] {
                v.input(Input { kind: 5, x, y });
            }
            let item = copy(&h).await;
            sleep(Duration::from_millis(45)).await;
            assert!(
                !h.media
                    .lock()
                    .unwrap()
                    .try_iter()
                    .any(|m| matches!(m,Media::Input(i) if i.x==25)),
                "paste preceded clipboard write"
            );
            if blur {
                v.input(Input {
                    kind: RESET,
                    x: 0,
                    y: 0,
                });
            }
            h.copy_finished(item.serial, written);
            while v.clipboard.status() == 1 {
                sleep(Duration::from_millis(4)).await;
            }
            sleep(Duration::from_millis(90)).await;
            assert_eq!(
                h.media
                    .lock()
                    .unwrap()
                    .try_iter()
                    .filter(|m| matches!(m,Media::Input(i) if i.x==25 && i.y==1))
                    .count(),
                usize::from(written && !blur)
            );
        }
    };
    tokio::select! {r=screen=>panic!("{r:?}"),r=viewer=>panic!("{r:?}"),_=test=>{}}
}
#[tokio::test]
async fn file_paste_after_native_write_quic_and_tcp() {
    for mode in [0, crate::protocol::TCP_ONLY] {
        for files in [true, false] {
            timeout(Duration::from_secs(12), on_link(mode, files))
                .await
                .unwrap();
        }
    }
}

// Native clipboard copies, unlike explicit legacy offers, must not wait for
// a user to open the transfer panel on either side.
fn list(paths: &[&Path]) -> Vec<u8> {
    let mut data = Vec::new();
    for p in paths {
        data.extend_from_slice(p.to_str().unwrap().as_bytes());
        data.push(0);
    }
    data
}
#[tokio::test]
async fn native_download_paste_exposes_only_the_selected_items_in_both_directions() {
    for host in [true, false] {
        let temp = Scratch::new();
        let inbox = temp.0.join("Application Support");
        let downloads = temp.0.join("Downloads");
        let target = downloads.join("Luma Direct");
        fs::create_dir_all(&target).unwrap();
        let original = temp.0.join("测试.txt");
        fs::write(&original, b"the selected file").unwrap();
        let (a, b) = (Files::default(), Files::default());
        let (_a, _b) = (
            a.activate(true, host).unwrap(),
            b.activate(true, !host).unwrap(),
        );
        assert!(b.roots(Some(inbox.clone()), Some(downloads.clone())));
        assert!(a.native_paths(&list(&[&original]), false));
        let item = delivered(&a, &b).await;
        let data = std::str::from_utf8(&item.data).unwrap();
        let paths = data
            .split_terminator('\0')
            .map(Path::new)
            .collect::<Vec<_>>();
        assert_eq!(paths.len(), 1);
        let selected = paths[0];
        assert_eq!(selected.file_name(), original.file_name());
        assert!(selected.starts_with(&inbox));
        assert_eq!(fs::read_dir(&target).unwrap().count(), 0);
        b.written_at(item.serial, true, 50);
        pump(&a, &b, &a, SENT, true).await;
        // Repeated native paste into both user-visible locations still works.
        storage::cache::check_now(&inbox, 50, true);
        for dir in [&downloads, &target] {
            let paste = dir.join(selected.file_name().unwrap());
            fs::copy(selected, &paste).unwrap();
            assert_eq!(fs::read(paste).unwrap(), b"the selected file");
        }
        assert_eq!(fs::read_dir(&downloads).unwrap().count(), 2);
        assert_eq!(fs::read_dir(&target).unwrap().count(), 1);
        storage::cache::check_now(&inbox, 51, false);
        assert!(!selected.exists());
        assert!(downloads.join("测试.txt").is_file() && target.join("测试.txt").is_file());
        assert!(original.is_file());
    }
}

#[tokio::test]
async fn native_file_selection_arrives_without_a_panel_in_either_direction() {
    let temp = Scratch::new();
    let input = temp.0.join("中文 🌍");
    fs::create_dir_all(input.join("empty")).unwrap();
    fs::write(input.join("item"), "local").unwrap();
    for host in [true, false] {
        let a = Files::default();
        let b = Files::default();
        let _a = a.activate(true, host).unwrap();
        let _b = b.activate(true, !host).unwrap();
        b.root(temp.0.join("target"));
        assert!(a.native_paths(&list(&[&input]), false));
        let item = delivered(&a, &b).await;
        assert_eq!(item.kind, LOCAL_PATHS);
        let path = Path::new(
            std::str::from_utf8(&item.data)
                .unwrap()
                .trim_end_matches('\0'),
        );
        assert_eq!(fs::read(path.join("item")).unwrap(), b"local");
        assert!(path.join("empty").is_dir());
        b.written(item.serial, true);
        pump(&a, &b, &a, SENT, true).await;
        assert!(!a.consume_paste());
        assert!(!b.moved(item.serial));
        assert!(input.exists());
    }
}

#[tokio::test]
async fn cut_requires_witness_and_keeps_a_local_recoverable_copy() {
    let temp = Scratch::new();
    for host in [true, false] {
        let input = temp.0.join("目录");
        let file = temp.0.join("文件.txt");
        let recovery = temp.0.join(if host { "mac" } else { "windows" });
        fs::create_dir_all(input.join("empty")).unwrap();
        fs::write(input.join("item"), "abc").unwrap();
        fs::write(&file, "demo").unwrap();
        let a = Files::default();
        let b = Files::default();
        let _a = a.activate(true, host).unwrap();
        let _b = b.activate(true, !host).unwrap();
        let sender_cache = temp.0.join("sender-cache");
        assert!(a.roots(Some(sender_cache.clone()), Some(recovery.clone())));
        assert!(b.roots(Some(temp.0.join("receiver")), None));
        assert!(a.native_paths(&list(&[&input, &file]), true));
        assert!(a.push(true));
        let item = delivered(&a, &b).await;
        assert_eq!(item.kind, LOCAL_CUT);
        assert!(!b.moved(item.serial), "clipboard not yet written");
        b.written(item.serial, true);
        pump(&a, &b, &a, CUT_READY, true).await;
        assert!(a.consume_paste());
        assert!(!a.consume_paste());
        assert!(!b.moved(item.serial + 1));
        assert!(
            input.exists() && file.exists(),
            "clipboard receipt is not a paste"
        );
        assert!(b.moved(item.serial));
        pump(&a, &b, &a, MOVED, true).await;
        assert!(!sender_cache.exists());
        assert!(!input.exists() && !file.exists());
        let saved = fs::read_dir(recovery.join("Luma Direct").join("剪切备份"))
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path();
        assert_eq!(fs::read(saved.join("文件.txt")).unwrap(), b"demo");
        assert_eq!(fs::read(saved.join("目录/item")).unwrap(), b"abc");
        assert!(saved.join("目录/empty").is_dir());
    }
}
#[tokio::test]
async fn cut_rejects_replaced_sources_interruption_and_expired_clipboard() {
    for change in 0..5 {
        let temp = Scratch::new();
        let input = temp.0.join("folder");
        fs::create_dir(&input).unwrap();
        let file = input.join("x");
        fs::write(&file, b"abc").unwrap();
        let a = Files::default();
        let b = Files::default();
        let _a = a.activate(true, false).unwrap();
        let _b = b.activate(true, true).unwrap();
        let backup = temp.0.join("backup");
        a.root(backup.clone());
        b.root(temp.0.join("receiver"));
        assert!(a.native_paths(&list(&[&input]), true));
        let item = delivered(&a, &b).await;
        b.written(item.serial, change != 4);
        if change == 4 {
            pump(&a, &b, &a, FAILED, true).await;
            assert_eq!(
                b.info().state,
                SAVED,
                "clipboard write failed after disk commit"
            );
            assert!(!b.moved(item.serial));
        } else {
            pump(&a, &b, &a, CUT_READY, true).await;
            match change {
                0 => {
                    let t = fs::metadata(&file).unwrap().modified().unwrap();
                    fs::write(&file, b"def").unwrap();
                    fs::OpenOptions::new()
                        .write(true)
                        .open(&file)
                        .unwrap()
                        .set_modified(t)
                        .unwrap();
                }
                1 => fs::write(input.join("new"), b"z").unwrap(),
                2 => a.changed(),
                _ => {
                    fs::rename(&file, temp.0.join("prior")).unwrap();
                    fs::write(&file, b"abc").unwrap();
                }
            }
            assert!(b.moved(item.serial));
            if change == 2 {
                for _ in 0..12 {
                    relay(&b, &a, true).await;
                }
                assert_eq!(a.info().state, IDLE);
            } else {
                pump(&a, &b, &a, KEPT, true).await;
            }
        }
        assert!(file.is_file());
        assert!(!backup.exists());
    }
}

#[tokio::test]
async fn native_copy_can_replace_a_committed_incoming_file_without_racing_its_receipt() {
    let tmp = Scratch::new();
    let original = tmp.0.join("first");
    let local = tmp.0.join("second");
    fs::write(&original, b"a").unwrap();
    fs::write(&local, b"b").unwrap();
    let a = Files::default();
    let b = Files::default();
    let _a = a.activate(true, true).unwrap();
    let _b = b.activate(true, false).unwrap();
    a.root(tmp.0.join("a"));
    b.root(tmp.0.join("b"));
    assert!(a.native_paths(&list(&[&original]), true));
    let item = delivered(&a, &b).await;
    // The watcher reads a second local selection between ld_file_read and
    // disk processing of the superseded first native clipboard receipt.
    b.changed();
    assert!(b.native_paths(&list(&[&local]), false));
    b.written(item.serial, false);
    assert!(b.push(true));
    let newer = delivered(&b, &a).await;
    assert_eq!(newer.kind, LOCAL_PATHS);
    let name = std::str::from_utf8(&newer.data)
        .unwrap()
        .trim_end_matches('\0');
    assert_eq!(fs::read(name).unwrap(), b"b");
    a.written(newer.serial, true);
    pump(&a, &b, &b, SENT, true).await;
    assert!(b.consume_paste());
    assert!(!b.moved(item.serial));
    assert!(local.exists() && original.exists());
}
#[tokio::test]
async fn cut_cannot_finish_on_a_misbound_ticket_or_after_a_newer_copy() {
    let tmp = Scratch::new();
    let src = tmp.0.join("cut");
    fs::write(&src, b"contents").unwrap();
    for host in [true, false] {
        let a = Files::default();
        let b = Files::default();
        let _a = a.activate(true, host).unwrap();
        let _b = b.activate(true, !host).unwrap();
        a.root(tmp.0.join("source"));
        b.root(tmp.0.join("target"));
        assert!(a.native_paths(&list(&[&src]), true));
        let item = delivered(&a, &b).await;
        b.written(item.serial, true);
        pump(&a, &b, &a, CUT_READY, true).await;
        let bogus = worker::extension(MOVED_TO_DESTINATION, item.serial, [0; 16]);
        a.receive(bogus.slice(PREFIX..)).unwrap();
        for _ in 0..4 {
            relay(&a, &b, true).await;
        }
        assert_eq!(a.info().state, CUT_READY);
        assert!(src.exists());
        a.supersede_outgoing();
        assert!(b.moved(item.serial));
        for _ in 0..8 {
            relay(&b, &a, true).await;
        }
        assert_eq!(a.info().state, IDLE);
        assert!(src.exists());
    }
}
