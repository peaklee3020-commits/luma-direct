//! Simulate A viewing B and B viewing C with the same initial B vault.
//! No desktop, OS credentials, VPN inventory or application ports.
use super::*;
use crate::access::Vault;
use std::net::Ipv4Addr;
use tokio::task::JoinHandle;

struct Route {
    host: Arc<Session>,
    viewer: Arc<Session>,
    worker: JoinHandle<Result<()>>,
    controller: JoinHandle<Result<()>>,
    target: SocketAddr,
}

impl Route {
    async fn start(vault: &Vault, tcp: bool) -> Self {
        let config = Config {
            platform: 1,
            max_edge: 1920,
            fps: 60,
            mbps: 24,
            codec: 1,
            flags: 0,
        };
        let (mut host, inbound) = Session::new(true, config);
        let h = Arc::get_mut(&mut host).unwrap();
        h.bind_ip = Some(Ipv4Addr::LOCALHOST.into());
        h.policy.vault = vault.clone();
        let (mut viewer, outbound) = Session::new(
            false,
            Config {
                platform: 2,
                flags: if tcp { TCP_ONLY } else { 0 },
                ..config
            },
        );
        Arc::get_mut(&mut viewer).unwrap().policy = Policy {
            vault: vault.clone(),
            login: REQUEST,
        };
        let target = SocketAddr::from((Ipv4Addr::LOCALHOST, port()));
        let state = host.clone();
        let worker = tokio::spawn(async move {
            state
                .run(String::new(), target.port(), "14521873".into(), inbound)
                .await
        });
        event(&host, READY).await;
        let state = viewer.clone();
        let controller = tokio::spawn(async move {
            state
                .run(target.to_string(), 0, "14521873".into(), outbound)
                .await
        });
        let approval = event(&host, APPROVE).await;
        assert_ne!(approval.config.flags & CAN_TRUST, 0);
        host.grant.store(true, Relaxed);
        host.approved.notify_one();
        event(&host, LIVE).await;
        event(&viewer, LIVE).await;
        assert_eq!(host.stats().transport, if tcp { 2 } else { 1 });
        assert_eq!(host.stats().transport, viewer.stats().transport);
        Self {
            host,
            viewer,
            worker,
            controller,
            target,
        }
    }

    async fn transfer(&self, id: u8) {
        let sample = Input {
            kind: MOVE,
            x: 100 + i32::from(id),
            y: 303,
        };
        self.viewer.input(sample);
        let video = [0, 0, 0, 1, 0x65, id];
        assert!(self.host.video(&video, 1280, 720, 1, true));
        let mut got_input = false;
        let mut got_video = false;
        while !got_input || !got_video {
            if let Ok(Media::Input(i)) = self.host.media.lock().unwrap().try_recv() {
                assert_eq!(sample, i);
                got_input = true;
            }
            if let Ok(Media::Video(f)) = self.viewer.media.lock().unwrap().try_recv() {
                assert_eq!(video.as_slice(), f.data.as_ref());
                self.viewer.video_consumed();
                got_video = true;
            }
            sleep(Duration::from_millis(2)).await;
        }
    }

    async fn stop(self, from_host: bool) {
        if from_host {
            self.host.cancel.notify_one();
        } else {
            self.viewer.cancel.notify_one();
        }
        let (a, b) = tokio::join!(self.worker, self.controller);
        a.unwrap().unwrap();
        b.unwrap().unwrap();
    }
}

async fn exercise(viewer_first: bool, tcp: bool) {
    let mut latest = Vault::default();
    latest
        .configure(true, false, "synthetic passphrase")
        .unwrap();
    let first = Route::start(&latest, tcp).await;
    first.transfer(5).await;
    let second = Route::start(&latest, !tcp).await;
    let (ab, bc) = if viewer_first {
        (&second, &first)
    } else {
        (&first, &second)
    };
    assert_ne!(ab.target, bc.target);
    let inbound = ab.host.enrolled.lock().unwrap().take().unwrap();
    let outbound = bc.viewer.enrolled.lock().unwrap().take().unwrap();
    assert!(inbound.inbound && !outbound.inbound && outbound.peer == bc.target);
    // The UI always applies the next enrollment to its latest copy.
    let updates = if viewer_first {
        [outbound, inbound]
    } else {
        [inbound, outbound]
    };
    for device in updates {
        let mut next = latest.clone();
        next.add(device).unwrap();
        latest = Vault::decode(&next.encode()).unwrap();
    }
    assert_eq!(latest.devices.len(), 2);
    assert_eq!(latest.trusted_endpoint(0).unwrap(), bc.target.to_string());
    tokio::join!(first.transfer(11), second.transfer(23));
    // Stop B's first role. The other route must still carry video and input.
    first.stop(!viewer_first).await;
    second.transfer(42).await;
    second.stop(viewer_first).await;
}

#[tokio::test]
async fn viewer_then_host_and_host_then_viewer_keep_separate_lifetimes() {
    timeout(Duration::from_secs(20), async {
        exercise(true, false).await;
        exercise(false, true).await;
    })
    .await
    .unwrap();
}
