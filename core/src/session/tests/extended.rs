use super::*;
use crate::access::{Vault, PASSWORD, PIN};
use crate::exchange::TEXT;
const PASS: &str = "test-only passphrase 1";
const TEMP: &str = "26184591";

fn endpoint(host: bool, vault: &Vault, login: u8, flags: u32) -> (Arc<Session>, Channels) {
    let (mut s, c) = Session::new(
        host,
        Config {
            platform: if host { 2 } else { 1 },
            max_edge: 1920,
            fps: 60,
            mbps: 18,
            codec: 1,
            flags,
        },
    );
    let settings = Arc::get_mut(&mut s).unwrap();
    if host {
        settings.bind_ip = Some(std::net::Ipv4Addr::LOCALHOST.into());
    }
    settings.policy = Policy {
        vault: vault.clone(),
        login,
    };
    (s, c)
}
struct Pair {
    p: u16,
    screen: Vault,
    viewer: Vault,
}
impl Pair {
    fn new() -> Self {
        let mut v = Vault::default();
        v.configure(true, false, PASS).unwrap();
        Self {
            p: port(),
            screen: v,
            viewer: Vault::default(),
        }
    }
    async fn login(
        &mut self,
        method: u8,
        secret: &str,
        decision: Option<bool>,
        success: bool,
        flags: u32,
    ) {
        let (h, _) = endpoint(true, &self.screen, PIN, flags);
        let (v, _) = endpoint(false, &self.viewer, method, flags);
        let network = async {
            let connected = Notify::new();
            let attempt = async {
                event(&h, READY).await;
                connected.notify_one();
                let target = SocketAddr::from(([127, 0, 0, 1], self.p));
                let result = v.client_pair(target, port(), secret).await;
                assert_eq!(result.is_ok(), success);
                if !success {
                    return false;
                }
                assert_eq!(result.unwrap().1.platform, 2);
                true
            };
            let consent = async {
                if let Some(grant) = decision {
                    connected.notified().await;
                    let e = event(&h, APPROVE).await;
                    assert_eq!(e.config.flags & CAN_TRUST != 0, method & REQUEST != 0);
                    assert_eq!(h.wants(), 0);
                    h.grant.store(grant, Relaxed);
                    h.approved.notify_one();
                }
            };
            let server = async {
                let result = h.host_pair("", self.p, TEMP).await;
                assert!(result.is_ok());
                result.unwrap()
            };
            // Both ends keep the wire until the reply and optional token are read.
            if success {
                let (a, ok, ()) = tokio::join!(server, attempt, consent);
                assert!(ok);
                drop(a);
            } else {
                tokio::select! {_ = server =>panic!("bad credential accepted"), _=attempt=>{}}
            }
        };
        timeout(Duration::from_secs(12), network).await.unwrap();
        assert!(!h
            .events
            .lock()
            .unwrap()
            .try_iter()
            .any(|e| e.kind == APPROVE));
        let hkey = h.enrolled.lock().unwrap().take();
        let vkey = v.enrolled.lock().unwrap().take();
        let trusted = decision != Some(false) && method & REQUEST != 0 && success;
        assert_eq!(hkey.is_some(), trusted);
        assert_eq!(vkey.is_some(), trusted);
        if let (Some(a), Some(b)) = (hkey, vkey) {
            self.screen.add(a).unwrap();
            self.viewer.add(b).unwrap();
            self.screen = Vault::decode(&self.screen.encode()).unwrap();
            self.viewer = Vault::decode(&self.viewer.encode()).unwrap();
        }
    }
}

#[tokio::test]
async fn password_trust_reload_revoke_and_rotate() {
    let mut pair = Pair::new();
    let data = pair.screen.encode();
    assert!(!data.windows(PASS.len()).any(|w| w == PASS.as_bytes()));
    for len in 1..data.len() {
        assert!(Vault::decode(&data[..len]).is_none());
    }
    pair.login(
        PASSWORD,
        "Incorrect test-only credentials",
        None,
        false,
        TCP_ONLY,
    )
    .await;
    pair.login(PASSWORD, PASS, None, true, 0).await;
    pair.login(PASSWORD | REQUEST, PASS, Some(false), true, TCP_ONLY)
        .await;
    assert!(pair.screen.devices.is_empty());
    pair.login(PIN | REQUEST, TEMP, Some(true), true, TCP_ONLY)
        .await;
    assert!(pair.screen.trusted_endpoint(0).is_none());
    assert_eq!(
        pair.viewer.trusted_endpoint(0),
        Some(format!("127.0.0.1:{}", pair.p))
    );
    pair.login(TRUSTED, "", None, true, 0).await;
    pair.screen.configure(true, true, "").unwrap();
    pair.login(PASSWORD, PASS, Some(false), true, TCP_ONLY)
        .await;
    pair.login(TRUSTED, "", None, true, TCP_ONLY).await;
    pair.screen.devices.clear();
    pair.login(TRUSTED, "", None, false, TCP_ONLY).await;
    pair.login(PIN | REQUEST, TEMP, Some(true), true, TCP_ONLY)
        .await;
    pair.screen
        .configure(true, false, "Another test-only passphrase")
        .unwrap();
    assert!(pair.screen.devices.is_empty());
    pair.login(TRUSTED, "", None, false, TCP_ONLY).await;
    pair.login(PASSWORD, PASS, None, false, TCP_ONLY).await;
    pair.screen.configure(false, false, "").unwrap();
    assert!(!pair.screen.enabled());
    pair.login(PIN, TEMP, Some(false), true, TCP_ONLY).await;
}

#[tokio::test]
async fn personal_access_survives_restart_without_an_approval_dialog() {
    use crate::ffi::{ld_vault_configure, ld_vault_flags};
    let mut pair = Pair::new();
    let old = pair.screen.encode();
    // Unknown/contradictory policy combinations must leave the active settings intact.
    for bad in [2, 4, 6, 7, 9, 255] {
        assert_eq!(
            unsafe { ld_vault_configure(&mut pair.screen, bad, c"".as_ptr()) },
            0
        );
        assert_eq!(pair.screen.encode().as_slice(), old.as_slice());
    }
    assert_eq!(
        unsafe { ld_vault_configure(&mut pair.screen, 5, c"".as_ptr()) },
        1
    );
    pair.screen = Vault::decode(&pair.screen.encode()).unwrap();
    assert_eq!(ld_vault_flags(&pair.screen), 5);
    pair.login(PIN | REQUEST, "00000000", None, false, 0).await;
    pair.login(
        PASSWORD | REQUEST,
        "wrong test-only password",
        None,
        false,
        TCP_ONLY,
    )
    .await;
    assert!(pair.screen.devices.is_empty());
    pair.login(PASSWORD, PASS, None, true, 0).await;
    pair.login(PIN, TEMP, None, true, TCP_ONLY).await;
    assert!(pair.screen.devices.is_empty());
    pair.login(PIN | REQUEST, TEMP, None, true, 0).await;
    assert_eq!(pair.screen.devices.len(), 1);
    pair.login(TRUSTED, "", None, true, TCP_ONLY).await;
    pair.screen.devices.clear();
    pair.login(TRUSTED, "", None, false, 0).await;
    pair.login(PASSWORD | REQUEST, PASS, None, true, TCP_ONLY)
        .await;
    pair.login(TRUSTED, "", None, true, 0).await;
    assert_eq!(
        unsafe { ld_vault_configure(&mut pair.screen, 3, c"".as_ptr()) },
        1
    );
    pair.login(TRUSTED, "", None, true, 0).await;
    pair.login(PIN, TEMP, Some(false), true, 0).await;
    pair.login(PASSWORD, PASS, Some(false), true, TCP_ONLY)
        .await;
    assert_eq!(
        unsafe { ld_vault_configure(&mut pair.screen, 0, c"".as_ptr()) },
        1
    );
    assert_eq!(ld_vault_flags(&pair.screen), 0);
    assert!(pair.screen.devices.is_empty());
    assert_eq!(
        unsafe { ld_vault_configure(&mut pair.screen, 5, c"".as_ptr()) },
        0
    );
    pair.login(PIN, TEMP, Some(false), true, TCP_ONLY).await;
}

async fn transfer(tcp: u32) {
    let (h, hc) = endpoint(true, &Vault::default(), PIN, AUDIO | CLIP | tcp);
    let (v, vc) = endpoint(false, &Vault::default(), PIN, AUDIO | CLIP | tcp);
    let p = port();
    let q = port();
    let sender = h.run(format!("127.0.0.1:{q}"), p, TEMP.to_owned(), hc);
    let ready = Notify::new();
    let receiver = async {
        ready.notified().await;
        v.run(format!("127.0.0.1:{p}"), q, TEMP.to_owned(), vc)
            .await
    };
    let check = async {
        event(&h, READY).await;
        ready.notify_one();
        event(&h, APPROVE).await;
        assert!(!h.feature(AUDIO) && !v.feature(CLIP));
        h.approved.notify_one();
        event(&v, LIVE).await;
        assert!(h.feature(AUDIO) && h.feature(CLIP) && v.feature(AUDIO) && v.feature(CLIP));
        let msg = "中文 / Documents / 🥝\r\n".repeat(18000);
        let response = "Mac ← Windows";
        v.clipboard.publish(TEXT, msg.as_bytes());
        h.clipboard.publish(TEXT, response.as_bytes());
        h.audio.push(Bytes::from_static(&[0, 0, 0, 5, 8, 9]));
        loop {
            if h.clipboard.incoming.lock().unwrap().is_some()
                && v.clipboard.incoming.lock().unwrap().is_some()
            {
                break;
            }
            sleep(Duration::from_millis(5)).await
        }
        let h_copy = h.clipboard.incoming.lock().unwrap().take().unwrap();
        let v_copy = v.clipboard.incoming.lock().unwrap().take().unwrap();
        assert_eq!(h_copy.data, msg);
        assert_eq!(v_copy.data, response);
        assert_eq!(v.clipboard.status(), 1);
        h.copy_finished(h_copy.serial, true);
        v.copy_finished(v_copy.serial, false);
        while h.clipboard.status() == 1 || v.clipboard.status() == 1 {
            sleep(Duration::from_millis(5)).await;
        }
        assert_eq!(h.clipboard.status(), 3);
        assert_eq!(v.clipboard.status(), 2);
        let payload = loop {
            if let Some(b) = v.audio.pop(false) {
                break b;
            }
            sleep(Duration::from_millis(5)).await
        };
        assert_eq!(&payload[..], &[0, 0, 0, 5, 8, 9]);
    };
    tokio::select! {r=sender=>panic!("{r:?}"),r=receiver=>panic!("{r:?}"),_=check=>{}}
}
#[tokio::test]
async fn clipboard_duplex_audio_quic_and_tcp() {
    for mode in [0, TCP_ONLY] {
        timeout(Duration::from_secs(8), transfer(mode))
            .await
            .unwrap();
    }
}
#[test]
fn neither_peer_can_expand_permissions() {
    let mut base = Config {
        platform: 1,
        max_edge: 1920,
        fps: 60,
        mbps: 18,
        codec: 1,
        flags: 0,
    };
    for a in [0, AUDIO, CLIP, CLIP | AUDIO] {
        for b in [0, AUDIO, CLIP, CLIP | AUDIO, CLIP | AUDIO | VIEW_ONLY] {
            base.flags = a;
            let n = base.negotiate(Config { flags: b, ..base });
            assert_eq!(n.flags & AUDIO, a & b & AUDIO);
            assert_eq!(
                n.flags & CLIP,
                if b & VIEW_ONLY != 0 { 0 } else { a & b & CLIP }
            );
        }
    }
}

#[tokio::test]
async fn temporary_code_rotates_on_manual_and_unattended_listeners() {
    let blank = Vault::default();
    for flags in [0, TCP_ONLY] {
        let (manual, _) = endpoint(true, &blank, PIN, flags);
        let (viewer, _) = endpoint(false, &blank, PIN, flags);
        let target = SocketAddr::from(([127, 0, 0, 1], port()));
        let host = manual.host_pair_for("", target.port(), TEMP, Duration::from_millis(300));
        let connect = async {
            event(&manual, READY).await;
            let first = event(&manual, NEW_PIN).await.text;
            assert_ne!(first, TEMP);
            assert!(viewer.client_pair(target, 0, TEMP).await.is_err());
            let next = event(&manual, NEW_PIN).await.text;
            assert_ne!(next, first);
            viewer.client_pair(target, 0, &next).await.unwrap()
        };
        let approve = async {
            let prompt = event(&manual, APPROVE).await;
            assert_eq!(prompt.config.flags & CAN_TRUST, 0);
            assert!(!manual.prepare_rebind());
            assert!(!manual.active.load(Relaxed));
            manual.approved.notify_one();
        };
        let (server, _client, ()) = timeout(Duration::from_secs(6), async {
            tokio::join!(host, connect, approve)
        })
        .await
        .unwrap();
        server.unwrap();
        // The authentication guard is gone, but the admitted session owns
        // the slot even before supervise marks it active.
        assert!(!manual.prepare_rebind());
        assert!(!manual.access().native().vault.enabled());
        assert!(manual.enrolled.lock().unwrap().is_none());
    }
    let pair = Pair::new();
    let (host, _) = endpoint(true, &pair.screen, PIN, TCP_ONLY);
    let (viewer, _) = endpoint(false, &blank, PASSWORD, TCP_ONLY);
    let connect = async {
        event(&host, READY).await;
        let new_code = event(&host, NEW_PIN).await.text;
        assert_ne!(new_code, TEMP);
        assert!(new_code.len() == 8 && new_code.bytes().all(|b| b.is_ascii_digit()));
        let target = SocketAddr::from(([127, 0, 0, 1], pair.p));
        // Even after rotation a valid fixed password uses the same listener.
        viewer.client_pair(target, port(), PASS).await.unwrap()
    };
    let listen = host.host_pair_for("", pair.p, TEMP, Duration::from_millis(125));
    let (h, _) = timeout(Duration::from_secs(8), async {
        tokio::join!(listen, connect)
    })
    .await
    .unwrap();
    assert!(h.is_ok());
}

#[tokio::test]
async fn five_invalid_attempts_pause_unattended_access() {
    let pair = Pair::new();
    let (host, _) = endpoint(true, &pair.screen, PIN, TCP_ONLY);
    let attempt = async {
        event(&host, READY).await;
        let target = SocketAddr::from(([127, 0, 0, 1], pair.p));
        for _ in 0..5 {
            let (viewer, _) = endpoint(false, &pair.viewer, PIN, TCP_ONLY);
            assert!(viewer
                .client_pair(target, port(), "51244162")
                .await
                .is_err());
        }
        event(&host, LOCKOUT).await;
    };
    let (server, ()) = timeout(Duration::from_secs(10), async {
        tokio::join!(host.host_pair("", pair.p, TEMP), attempt)
    })
    .await
    .unwrap();
    assert!(server.is_err());
    assert!(!host.prepare_rebind(), "a locked-out share is never idle");
    assert!(!host.feature(AUDIO));
}
