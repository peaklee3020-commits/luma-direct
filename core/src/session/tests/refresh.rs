//! In-memory vault edits against temporary loopback HTTPS and native endpoints.
//! No application credentials, interface listing, screen capture or production ports.
use super::*;
use crate::{
    access::{PASSWORD, PIN},
    browser::{
        http::tests::Browser,
        links::{ld_web_add, ld_web_change, ld_web_token, Links},
    },
};
use std::net::Ipv4Addr;
use tokio::{io::AsyncWriteExt, net::TcpStream, task::JoinHandle};

const PIN_CODE: &str = "23571684";
const CONFIG: Config = Config {
    platform: 1,
    max_edge: 1920,
    fps: 60,
    mbps: 20,
    flags: 0,
    codec: 1,
};

fn token(vault: &Vault, index: u32) -> String {
    let mut bytes = [0u8; 65];
    assert_eq!(
        unsafe { ld_web_token(vault, index, bytes.as_mut_ptr().cast(), bytes.len()) },
        64
    );
    String::from_utf8(bytes[..64].to_vec()).unwrap()
}

fn edit(vault: &mut Vault, index: u32, action: u32) {
    assert!((1..=4).contains(&action));
    assert_eq!(unsafe { ld_web_change(vault, index, action) }, 1);
}

fn reader() -> (Vault, String) {
    let (web, token) = Links::loopback_reader();
    let mut vault = Vault::default();
    vault.web = web;
    (vault, token)
}

struct Fixture {
    host: Arc<Session>,
    task: JoinHandle<Result<()>>,
    native: SocketAddr,
    web: SocketAddr,
}

impl Fixture {
    async fn start(vault: &Vault) -> Self {
        let (mut host, channels) = Session::new(true, CONFIG);
        let h = Arc::get_mut(&mut host).unwrap();
        h.bind_ip = Some(Ipv4Addr::LOCALHOST.into());
        h.install_policy(Policy {
            vault: vault.clone(),
            login: PIN,
        });
        let service = reserve_loopback();
        let web = service.local_addr().unwrap();
        let native = SocketAddr::from((Ipv4Addr::LOCALHOST, port()));
        let s = host.clone();
        let task = tokio::spawn(async move {
            s.run_with_web_port(
                String::new(),
                native.port(),
                PIN_CODE.into(),
                channels,
                web.port(),
            )
            .await
        });
        event(&host, READY).await;
        Self {
            host,
            task,
            native,
            web,
        }
    }

    async fn available(&self, expected: bool) {
        loop {
            assert!(!self.task.is_finished());
            if TcpStream::connect(self.web).await.is_ok() == expected {
                return;
            }
            sleep(Duration::from_millis(5)).await;
        }
    }

    async fn stop(self) {
        self.host.cancel.notify_one();
        self.task.await.unwrap().unwrap();
        assert!(TcpStream::connect(self.web).await.is_err());
    }
}

#[tokio::test]
async fn first_and_last_links_and_certificates_change_without_rebinding_native() {
    timeout(Duration::from_secs(12), async {
        let f = Fixture::start(&Vault::default()).await;
        f.available(false).await;
        let (mut vault, old) = reader();
        assert!(f.host.refresh_access(&vault));
        f.available(true).await;
        let reader = Browser::new(f.web, &vault.web, old.clone());
        reader.assert_status(false).await;
        let mut previous = reader.connect().await.unwrap();
        // Hold a TLS request across a change to catch old per-connection snapshots.
        let addr = f.web;
        let header = format!(
            "POST /v1/info HTTP/1.1\r\nHost: {addr}\r\nOrigin: https://{addr}\r\n\
            Sec-Fetch-Site: same-origin\r\nAuthorization: Bearer {old}\r\n\
            Content-Type: application/json\r\nContent-Length: 2\r\n\r\n{{"
        );
        previous.write_all(header.as_bytes()).await.unwrap();
        sleep(Duration::from_millis(25)).await;
        assert_eq!(
            unsafe { ld_web_add(&mut vault, c"Other link".as_ptr(), 0) },
            1
        );
        let other = token(&vault, 1);
        edit(&mut vault, 0, 3);
        let new = token(&vault, 0);
        assert_ne!(new, old);
        assert!(f.host.refresh_access(&vault));
        previous.write_all(b"}").await.unwrap();
        let mut reply = String::new();
        previous.read_to_string(&mut reply).await.unwrap();
        assert!(reply.starts_with("HTTP/1.1 403"));
        for path in ["info", "offer"] {
            assert!(reader
                .request(path, Some(&old))
                .await
                .starts_with("HTTP/1.1 403"));
        }
        assert!(reader
            .request("info", Some(&new))
            .await
            .starts_with("HTTP/1.1 200"));
        let info = reader.request("info", Some(&other)).await;
        assert!(info.contains("Other link") && info.contains(r#""viewOnly":false"#));
        vault.web.renew_loopback();
        assert!(f.host.refresh_access(&vault));
        assert!(reader.connect().await.is_err());
        let renewed = Browser::new(f.web, &vault.web, new.clone());
        renewed.assert_status(false).await;
        // A native attempt must still use the original temporary code.
        let (v, vc) = Session::new(
            false,
            Config {
                platform: 2,
                flags: TCP_ONLY,
                ..CONFIG
            },
        );
        let client = v.clone();
        let native = f.native;
        let task =
            tokio::spawn(
                async move { client.run(native.to_string(), 0, PIN_CODE.into(), vc).await },
            );
        event(&f.host, APPROVE).await;
        edit(&mut vault, 1, 4);
        assert!(f.host.refresh_access(&vault));
        renewed.assert_status(true).await;
        f.host.approved.notify_one();
        event(&f.host, LIVE).await;
        event(&v, LIVE).await;
        edit(&mut vault, 0, 2);
        assert!(f.host.refresh_access(&vault));
        f.available(false).await;
        edit(&mut vault, 0, 1);
        assert!(f.host.refresh_access(&vault));
        f.available(true).await;
        renewed.assert_status(true).await;
        edit(&mut vault, 0, 4);
        assert!(f.host.refresh_access(&vault));
        f.available(false).await;
        let point = Input {
            kind: MOVE,
            x: 152,
            y: 185,
        };
        v.input(point);
        loop {
            if let Ok(Media::Input(input)) = f.host.media.lock().unwrap().try_recv() {
                assert_eq!(point, input);
                break;
            }
            sleep(Duration::from_millis(5)).await;
        }
        assert!(!f
            .host
            .events
            .lock()
            .unwrap()
            .try_iter()
            .any(|e| matches!(e.kind, READY | NEW_PIN | END)));
        f.stop().await;
        v.cancel.notify_one();
        task.await.unwrap().unwrap();
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn revoking_an_offer_awaiting_ice_releases_only_its_slot() {
    timeout(Duration::from_secs(8), async {
        let (mut vault, first) = reader();
        assert_eq!(
            unsafe { ld_web_add(&mut vault, c"Unrelated".as_ptr(), 0) },
            1
        );
        let second = token(&vault, 1);
        let f = Fixture::start(&vault).await;
        let browser = Browser::new(f.web, &vault.web, first.clone());
        let answer = browser.request("offer", Some(&first)).await;
        assert!(answer.starts_with("HTTP/1.1 200") && answer.contains("a=ice-lite"));
        assert!(!f.host.prepare_rebind());
        browser.assert_status(true).await;
        edit(&mut vault, 1, 3);
        assert!(f.host.refresh_access(&vault));
        browser.assert_status(true).await;
        assert!(browser
            .request("info", Some(&second))
            .await
            .starts_with("HTTP/1.1 403"));
        // Toggle twice without yielding. Coalesced watches must still
        // distinguish this authorization from a fresh one on the same link.
        edit(&mut vault, 0, 2);
        assert!(f.host.refresh_access(&vault));
        edit(&mut vault, 0, 1);
        assert!(f.host.refresh_access(&vault));
        while f.host.web_slot.available_permits() == 0 {
            sleep(Duration::from_millis(3)).await;
        }
        browser.assert_status(false).await;
        f.stop().await;
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn first_link_bind_error_is_visible_and_retried_automatically() {
    timeout(Duration::from_secs(8), async {
        let f = Fixture::start(&Vault::default()).await;
        let occupied = std::net::TcpListener::bind(f.web).unwrap();
        let (vault, token) = reader();
        assert!(f.host.refresh_access(&vault));
        assert!(event(&f.host, INFO).await.text.contains("重试"));
        drop(occupied);
        assert!(event(&f.host, INFO).await.text.contains("已恢复"));
        Browser::new(f.web, &vault.web, token)
            .assert_status(false)
            .await;
        f.stop().await;
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn native_password_refresh_rejects_the_previous_credential_on_the_same_listener() {
    timeout(Duration::from_secs(16), async {
        let mut vault = Vault::default();
        vault
            .configure(true, false, "test-only old password")
            .unwrap();
        let f = Fixture::start(&vault).await;
        vault
            .configure(true, false, "test-only new password")
            .unwrap();
        assert!(f.host.refresh_access(&vault));
        let (mut v, vc) = Session::new(
            false,
            Config {
                platform: 2,
                flags: TCP_ONLY,
                ..CONFIG
            },
        );
        Arc::get_mut(&mut v).unwrap().policy.login = PASSWORD;
        assert!(!v.refresh_access(&vault));
        assert!(v
            .client_pair(f.native, 0, "test-only old password")
            .await
            .is_err());
        let client = v.clone();
        let native = f.native;
        let task = tokio::spawn(async move {
            client
                .run(native.to_string(), 0, "test-only new password".into(), vc)
                .await
        });
        event(&f.host, LIVE).await;
        event(&v, LIVE).await;
        assert!(!f.host.prepare_rebind());
        vault.configure(false, false, "").unwrap();
        assert!(f.host.refresh_access(&vault));
        assert!(f.host.active.load(Relaxed));
        assert!(!f
            .host
            .events
            .lock()
            .unwrap()
            .try_iter()
            .any(|e| matches!(e.kind, APPROVE | NEW_PIN | READY)));
        f.stop().await;
        v.cancel.notify_one();
        task.await.unwrap().unwrap();
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn a_revocation_after_authentication_is_not_a_failed_password() {
    timeout(Duration::from_secs(10), async {
        let mut vault = Vault::default();
        vault.configure(true, false, "test-only password").unwrap();
        let f = Fixture::start(&vault).await;
        let (viewer, _) = Session::new(
            false,
            Config {
                platform: 2,
                flags: TCP_ONLY,
                ..CONFIG
            },
        );
        for _ in 0..4 {
            assert!(viewer.client_pair(f.native, 0, "00000000").await.is_err());
            assert!(event(&f.host, INFO).await.text.contains("验证失败"));
        }
        let policy = Policy {
            login: PASSWORD,
            ..Policy::default()
        };
        let mut wire = net::connect_tcp(f.native, 0).await.unwrap();
        policy
            .authenticate_client(&mut wire, f.native, "test-only password")
            .await
            .unwrap();
        vault.configure(false, false, "").unwrap();
        assert!(f.host.refresh_access(&vault));
        wire.tx
            .write_all(&viewer.config.encode_to(wire.session_secret.is_some()))
            .await
            .unwrap();
        assert!(event(&f.host, INFO).await.text.contains("授权已变更"));
        assert!(!f.task.is_finished());
        assert!(f.host.prepare_rebind());
        f.stop().await;
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn trusted_devices_can_be_added_and_revoked_without_restarting_the_listener() {
    timeout(Duration::from_secs(12), async {
        let mut vault = Vault::default();
        vault.configure(true, false, "test-only password").unwrap();
        let old = Device::new(SocketAddr::from((Ipv4Addr::LOCALHOST, 55123)), 2).unwrap();
        vault.add(old.clone()).unwrap();
        let f = Fixture::start(&vault).await;
        let viewer = |mut device: Device| {
            device.inbound = false;
            device.peer = f.native;
            let (mut v, channels) = Session::new(
                false,
                Config {
                    platform: 2,
                    ..CONFIG
                },
            );
            let settings = Arc::get_mut(&mut v).unwrap();
            settings.policy.login = TRUSTED;
            settings.policy.vault.add(device).unwrap();
            (v, channels)
        };
        vault.devices.clear();
        let new = Device::new(SocketAddr::from((Ipv4Addr::LOCALHOST, 55124)), 2).unwrap();
        vault.add(new.clone()).unwrap();
        assert!(f.host.refresh_access(&vault));
        let (denied, _) = viewer(old);
        assert!(denied.client_pair(f.native, 0, "").await.is_err());
        let (v, channels) = viewer(new);
        let client = v.clone();
        let target = f.native.to_string();
        let task =
            tokio::spawn(async move { client.run(target, 0, String::new(), channels).await });
        event(&f.host, LIVE).await;
        event(&v, LIVE).await;
        vault.devices.clear();
        assert!(f.host.refresh_access(&vault));
        assert!(f.host.active.load(Relaxed));
        f.stop().await;
        v.cancel.notify_one();
        task.await.unwrap().unwrap();
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn cancelling_a_viewer_or_revoking_a_password_dismisses_approval_promptly() {
    for flags in [0, TCP_ONLY] {
        for revoke in [false, true] {
            timeout(Duration::from_secs(12), async {
                let mut vault = Vault::default();
                if revoke {
                    vault
                        .configure(true, true, "confirm test password")
                        .unwrap();
                }
                let f = Fixture::start(&vault).await;
                let (mut v, vc) = Session::new(
                    false,
                    Config {
                        platform: 2,
                        flags,
                        ..CONFIG
                    },
                );
                let secret = if revoke {
                    Arc::get_mut(&mut v).unwrap().policy.login = PASSWORD;
                    "confirm test password"
                } else {
                    PIN_CODE
                };
                let client = v.clone();
                let native = f.native;
                let task = tokio::spawn(async move {
                    client.run(native.to_string(), 0, secret.into(), vc).await
                });
                event(&f.host, APPROVE).await;
                assert!(!f.host.prepare_rebind());
                if revoke {
                    vault.configure(false, false, "").unwrap();
                    assert!(f.host.refresh_access(&vault));
                } else {
                    v.cancel.notify_one();
                }
                let error = timeout(Duration::from_secs(2), f.task)
                    .await
                    .expect("stale 45-second prompt")
                    .unwrap()
                    .unwrap_err()
                    .to_string();
                assert!(error.contains(if revoke { "授权已变更" } else { "取消" }));
                assert!(!f.host.active.load(Relaxed));
                v.cancel.notify_one();
                let _ = task.await.unwrap();
            })
            .await
            .unwrap();
        }
    }
}

#[tokio::test]
async fn reserving_an_idle_listener_is_atomic_with_handshakes_and_browser_offers() {
    timeout(Duration::from_secs(8), async {
        let (unready, _) = Session::new(true, CONFIG);
        assert!(!unready.prepare_rebind());
        let (vault, token) = reader();
        let f = Fixture::start(&vault).await;
        let browser = Browser::new(f.web, &vault.web, token.clone());
        let partial = TcpStream::connect(f.native).await.unwrap();
        while f.host.admission.try_write().is_ok() {
            sleep(Duration::from_millis(2)).await;
        }
        assert!(!f.host.prepare_rebind());
        browser.assert_status(false).await;
        drop(partial);
        while f.host.admission.try_write().is_err() {
            sleep(Duration::from_millis(2)).await;
        }
        // QUIC has completed its transport handshake but has not yet
        // supplied a complete application login header.
        let mut quic = net::connect_udp(f.native, 0).await.unwrap();
        quic.tx.write_all(&[PIN]).await.unwrap();
        while f.host.admission.try_write().is_ok() {
            sleep(Duration::from_millis(2)).await;
        }
        assert!(!f.host.prepare_rebind());
        drop(quic);
        while f.host.admission.try_write().is_err() {
            sleep(Duration::from_millis(2)).await;
        }
        assert!(f.host.prepare_rebind());
        assert!(!f.host.prepare_rebind());
        browser.assert_status(true).await;
        assert!(browser
            .request("offer", Some(&token))
            .await
            .starts_with("HTTP/1.1 409"));
        assert!(net::connect_tcp(f.native, 0).await.is_err());
        f.stop().await;
    })
    .await
    .unwrap();
}
