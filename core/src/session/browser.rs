//! The authenticated WebRTC paths share one visible session, capture
//! budget and emergency-stop path as native controllers.
mod routes;
use super::*;
use crate::browser::{
    detail::{Image, Transfer},
    http::Pending,
    links::Grant,
    rtc::{BrowserEvent, RtcPeer},
};
use crate::keyboard::{self, Keyboard};

pub(super) struct Ready {
    peer: routes::Routes,
    label: String,
    config: Config,
    grant: Grant,
    displays: bool,
}

// Receiver feedback for the preceding interval. Disregard small exchanges
// such as keepalives on an idle desktop. Keep RTT as a separate upper bound.
#[derive(Default)]
struct LossControl {
    sent: u64,
    moderate: bool,
    recovery: u8,
    hold: u8,
    cut: u32,
}
impl LossControl {
    fn sample(&mut self, bytes: u64, loss: Option<f32>) {
        let delta = bytes.saturating_sub(self.sent);
        self.sent = bytes;
        let Some(loss) = loss.filter(|f| delta >= 32 * 1024 && f.is_finite()) else {
            return;
        };
        if loss >= 0.06 || (loss >= 0.02 && self.moderate) {
            self.cut = self.cut.max(if loss >= 0.12 {
                35
            } else if loss >= 0.06 {
                20
            } else {
                10
            });
            // Avoid jumping back above the bottleneck just after a cut.
            self.hold = 4;
            self.recovery = 12;
        } else if loss >= 0.01 {
            self.hold = self.hold.max(2);
        }
        self.moderate = loss >= 0.02;
    }
    fn limit(&mut self, current: u32, proposed: u32) -> u32 {
        let cut = std::mem::take(&mut self.cut);
        if cut > 0 {
            return (current * (100 - cut) / 100).max(2000).min(proposed);
        }
        if self.hold > 0 {
            self.hold -= 1;
            current.min(proposed)
        } else if self.recovery > 0 {
            self.recovery -= 1;
            proposed.min(current + (current / 40).max(200))
        } else {
            proposed
        }
    }
}

enum BrowserInput {
    Logical(Input),
    Tap(keyboard::TargetTap),
}
impl BrowserInput {
    fn apply(self, kb: &mut Keyboard, opts: keyboard::Options, out: impl FnMut(Input)) {
        match self {
            Self::Logical(i) => kb.process(i, opts, out, || false),
            Self::Tap(tap) => kb.target_tap(tap, out),
        }
    }
}

fn decode_input(mut data: Bytes, view_only: bool) -> Result<BrowserInput> {
    ensure!(!view_only, "此链接仅允许查看");
    ensure!(data.len() == 12, "浏览器输入格式错误");
    let i = Input {
        kind: data.get_u32(),
        x: data.get_i32(),
        y: data.get_i32(),
    };
    // The on-screen keyboard uses the host layout. LDK1 represents one
    // validated tap and cannot carry a standalone press, release or raw event.
    if i.kind == u32::from_be_bytes(*b"LDK1") {
        return keyboard::TargetTap::new(i.x, i.y)
            .map(BrowserInput::Tap)
            .context("无效的屏幕键盘快捷键");
    }
    ensure!(
        i.kind <= keyboard::SWITCH_APP
            && (i.kind != RESET || (i.x == 0 && i.y == 0))
            && keyboard::valid_viewer_input(i),
        "无效的浏览器输入"
    );
    Ok(BrowserInput::Logical(i))
}

impl Session {
    pub(super) async fn serve_gateways(
        &self,
        peer: &str,
        port: u16,
        offers: mpsc::Sender<Box<Pending>>,
    ) -> Result<()> {
        let filter = if peer.trim().is_empty() {
            None
        } else {
            Some(net::parse(peer)?.ip().to_canonical())
        };
        let mut updates = self.access().web.subscribe();
        let mut gateway: Option<Gateway> = None;
        let mut failed = false;
        loop {
            let links = updates.borrow_and_update().clone();
            if !links.enabled() || self.config.flags & TCP_ONLY != 0 {
                gateway = None;
                failed = false;
                if links.enabled() {
                    self.report(
                        INFO,
                        "WebRTC 需要 UDP · 仅 TCP 时浏览器访问暂停",
                        self.config,
                    );
                }
                drop(links);
                updates.changed().await?;
                continue;
            }
            // Keep the listener and all in-flight requests when keys or
            // certificates change. Each request reads the current grants.
            let ready = if let Some(server) = &mut gateway {
                server.refresh(&links)
            } else {
                Gateway::open(
                    &links,
                    self.config,
                    self.bind_ip,
                    filter,
                    port,
                    self.web_slot.clone(),
                    self.web_activity.clone(),
                )
                .map(|server| gateway = Some(server))
            };
            drop(links);
            if ready.is_ok() {
                if failed {
                    self.report(INFO, "浏览器访问已恢复", self.config);
                    failed = false;
                }
                let current = updates.clone();
                let server = gateway.as_mut().unwrap();
                tokio::select! {
                    biased;
                    _=updates.changed()=>continue,
                    _=server.serve(offers.clone(),current)=>{}
                }
            }
            gateway = None;
            if !failed {
                self.report(
                    INFO,
                    "浏览器访问未启动 · 请检查 HTTPS 证书和端口 49329，3 秒后重试",
                    self.config,
                );
                failed = true;
            }
            tokio::select! {
                _=updates.changed()=>{},
                _=tokio::time::sleep(Duration::from_secs(3))=>{}
            }
        }
    }

    async fn revoked(&self, grant: &Grant) {
        let mut links = self.access().web.subscribe();
        let _ = links.wait_for(|web| !web.permits(grant)).await;
    }

    pub(super) async fn wait_browser(&self, offers: &mut mpsc::Receiver<Box<Pending>>) -> Ready {
        while let Some(p) = offers.recv().await {
            if !self.access().web.borrow().permits(&p.grant) {
                p.revoked().await;
                continue;
            }
            if self.web_slot.is_closed() {
                p.busy().await;
                continue;
            }
            let Ok((candidate, answer)) =
                RtcPeer::accept(&p.offer.sdp, p.local, p.remote, p.config.flags & AUDIO != 0)
            else {
                p.incompatible().await;
                continue;
            };
            let endpoints = p.offer.paths.then_some(routes::Endpoints {
                local: p.local,
                remote: p.remote,
                audio: p.config.flags & AUDIO != 0,
            });
            let (secondary, additional_answer) = if let (Some(e), Some(raw)) =
                (endpoints, p.offer.direct.as_deref())
            {
                let attempt = tokio::select! {
                    biased;
                    _=self.revoked(&p.grant)=>continue,
                    result=timeout(Duration::from_secs(2),RtcPeer::direct(raw,e.audio,e.local,e.remote))=>result,
                };
                match attempt {
                    Ok(Ok((rtc, sdp))) => (Some(Box::new(rtc)), Some(sdp)),
                    _ => (None, None),
                }
            } else {
                (None, None)
            };
            let mut rtc = routes::Routes::new(Box::new(candidate), secondary, endpoints);
            let config = p.config;
            let displays = p.offer.displays;
            let label = format!(
                "WebRTC · #{} {} · {}",
                p.grant.index + 1,
                p.grant.name,
                p.remote
            );
            let grant = p.grant.clone();
            let answered = tokio::select! {
                biased;
                _=self.revoked(&grant)=>continue,
                result=p.answer(&answer,additional_answer.as_deref())=>result,
            };
            let Ok(_slot) = answered else {
                continue;
            };
            let start = rtc.start();
            let connected = tokio::select! {
                biased;
                _=self.revoked(&grant)=>continue,
                result=timeout(Duration::from_secs(15), start)=>result,
            };
            if matches!(connected, Ok(Ok(()))) {
                if self.web_slot.is_closed() || !self.access().web.borrow().permits(&grant) {
                    continue;
                }
                self.web_slot.close();
                return Ready {
                    peer: rtc,
                    label,
                    config,
                    grant,
                    displays,
                };
            }
        }
        // A failed optional listener must not end native sharing.
        std::future::pending().await
    }

    pub(super) async fn serve_browser(&self, ready: Ready, mut channels: Channels) -> Result<()> {
        let Ready {
            mut peer,
            label,
            config,
            grant,
            displays,
        } = ready;
        ensure!(
            self.access().web.borrow().permits(&grant),
            "浏览器链接已失效"
        );
        self.rate.transport.store(3, Relaxed);
        self.rate.limit.store(1, Relaxed);
        self.rate.target.store(config.mbps * 1000, Relaxed);
        self.stream_fps.store(config.fps, Relaxed);
        self.flags.store(config.flags, Relaxed);
        self.to_platform.store(config.platform, Relaxed);
        self.modern.store(true, Relaxed);
        self.displays.enabled.store(displays, Relaxed);
        self.key_needed.store(true, Relaxed);
        self.heard();
        self.active.store(true, Relaxed);
        self.report(LIVE, label, config);
        let mut kb = Keyboard::default();
        let opts = keyboard::Options {
            source: config.platform,
            target: self.config.platform,
            map: config.flags & MAP != 0,
            modern: true,
            move_files: false,
        };
        // At most eight modifier releases, the tap, then eight restores.
        let mut input = Vec::with_capacity(18);
        let start = Instant::now();
        let mut stamp = start;
        let mut min_rtt = u32::MAX;
        let mut timer = interval(Duration::from_secs(1));
        timer.set_missed_tick_behavior(MissedTickBehavior::Skip);
        timer.tick().await;
        let mut feedback = LossControl::default();
        let detail = config.flags & SHARP != 0;
        let next_image = || Image::receive(&self.still, &self.rate.sent, &self.rate.target);
        let image = next_image();
        tokio::pin!(image);
        let mut transfer = Transfer::new(start);
        let mut last_pli = None;
        let mut keyframe = || {
            let now = Instant::now();
            if last_pli.is_none_or(|p| now.duration_since(p) >= Duration::from_millis(180)) {
                self.key_needed.store(true, Relaxed);
                last_pli = Some(now);
            }
        };
        let stop = async {
            tokio::select! {
                biased;
                _=self.cancel.notified()=>false,
                _=self.revoked(&grant)=>true,
            }
        };
        tokio::pin!(stop);
        loop {
            tokio::select! {
                revoked=&mut stop=>{
                    // An explicit local stop must not be interpreted as an
                    // instruction to reconnect even if unattended access is on.
                    if peer.send(b"BYE").is_ok(){
                        let _=timeout(Duration::from_millis(180),async {
                            loop {
                                if matches!(peer.next().await,Err(_)|Ok(BrowserEvent::Closed)){break;}
                            }
                        }).await;
                    }
                    ensure!(!revoked, "浏览器链接已失效");
                    return Ok(());
                }
                e=peer.next()=> {
                    if let Some(forced)=peer.changed() {
                        if forced && config.flags&VIEW_ONLY==0{
                            kb.reset();
                            self.deliver_input(Input{kind:RESET,x:0,y:0}).await?;
                        }
                        transfer.cancel();
                        image.set(next_image());
                        self.key_needed.store(true, Relaxed);
                        min_rtt=u32::MAX;
                        feedback=LossControl::default();
                        peer.report(&self.routes);
                    }
                    match e? {
                        BrowserEvent::Closed=>return Ok(()),
                        BrowserEvent::Connected|BrowserEvent::Writable=>{},
                        BrowserEvent::Keyframe=>keyframe(),
                        BrowserEvent::Metrics{rtt,bytes,loss}=>{
                            if let Some(ms)=rtt {
                                self.heard();
                                self.rate.rtt.store(ms.clamp(1,9999),Relaxed);
                            }
                            feedback.sample(bytes,loss);
                        }
                        BrowserEvent::Input(b)=>{
                            self.heard();
                            match b.as_slice(){
                                b"BYE"=>return Ok(()),
                                b"PING"=>peer.send(b"PONG")?,
                                b"KEY"=>keyframe(),
                                cmd if displays && (cmd.starts_with(b"LDC1")||cmd.starts_with(b"LDA1"))=>{
                                    if self.web_display_command(cmd) {
                                        kb.reset();
                                        transfer.cancel();
                                    }
                                },
                                _ if b.len()==20 && b.starts_with(b"LDP1")=>{
                                    self.screen_meter.apply(Bytes::from(b).slice(4..))?;
                                },
                                _ if self.awaiting_display()=>{},
                                _=>{
                                    decode_input(Bytes::from(b), config.flags & VIEW_ONLY!=0)?
                                        .apply(&mut kb,opts,|v|input.push(v));
                                    for mapped in input.drain(..){
                                        self.deliver_input(mapped).await?;
                                    }
                                }
                            }
                        }
                    }
                },
                Some(b)=channels.video.recv(),if peer.writable()=>{
                    self.flush_directory();
                    if b[0]==DISPLAY_LIST {
                        if self.awaiting_display(){
                            kb.reset();
                            transfer.cancel();
                            // A compression task may already own pixels from
                            // the previous source, even at the same size.
                            image.set(next_image());
                        }
                        peer.send(&displays::web_directory(&b))?;
                        continue;
                    }
                    let (seq,frame)=Frame::decode(b.slice(PREFIX..),config.max_edge)?;
                    ensure!(frame.codec==1,"浏览器视频必须为 H.264");
                    transfer.cancel();
                    peer.video(&frame.data,frame.key,self.rate.target.load(Relaxed))?;
                    self.rate.acked.store(seq,Relaxed);
                    self.rate.count(frame.data.len(),start.elapsed(),frame.codec);
                },
                photo=&mut image,if detail && !transfer.enabled()=>{
                    transfer.offer(photo,self.rate.acked.load(Relaxed),peer.active().video_stamp());
                    image.set(next_image());
                },
                _=tokio::time::sleep_until(transfer.due.into()),if transfer.enabled()=>{
                    transfer.advance(peer.active(),self.rate.sent.load(Relaxed),self.rate.target.load(Relaxed))?;
                },
                b=self.audio.stream(),if config.flags&AUDIO!=0=>{
                    peer.active().audio(&b[PREFIX+4..])?;
                },
                _=timer.tick()=>{
                    peer.report(&self.routes);
                    let now=Instant::now();
                    let current=self.rate.target.load(Relaxed);
                    self.rate.update(config,now.duration_since(stamp).as_millis() as u32,&mut min_rtt);
                    if config.flags & ADAPTIVE != 0 {
                        let proposed=self.rate.target.load(Relaxed);
                        self.rate.target.store(feedback.limit(current,proposed),Relaxed);
                    }
                    stamp=now;
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn live_browser_follows_its_own_grant_across_vault_reload_and_row_removal() {
        use crate::browser::links::{ld_web_add, ld_web_change, ld_web_token, Links};
        use tokio::time::sleep;
        let config = Config {
            platform: 1,
            fps: 60,
            max_edge: 1920,
            mbps: 24,
            codec: 1,
            flags: VIEW_ONLY,
        };
        for action in [2, 3, 4] {
            let mut vault = Vault::default();
            vault.web = Links::loopback_reader().0;
            assert_eq!(unsafe { ld_web_add(&mut vault, c"Viewer".as_ptr(), 1) }, 1);
            let mut buf = [0u8; 65];
            assert_eq!(
                unsafe { ld_web_token(&vault, 1, buf.as_mut_ptr().cast(), buf.len()) },
                64
            );
            let token = std::str::from_utf8(&buf[..64]).unwrap();
            let (host, channels) = Session::new(true, config);
            assert!(host.refresh_access(&vault));
            let grant = host.access().web.borrow().authorize(token).unwrap();
            // Drive the live loop directly with a synthetic, loopback-only
            // peer. It never captures any screen or generates local input.
            let local = std::net::Ipv4Addr::LOCALHOST.into();
            let (peer, _) =
                RtcPeer::accept(&crate::browser::rtc::tests::offer(), local, local, false).unwrap();
            let ready = Ready {
                peer: routes::Routes::new(Box::new(peer), None, None),
                label: "Viewer".into(),
                displays: false,
                config,
                grant,
            };
            host.web_slot.close();
            let session = host.clone();
            let task = tokio::spawn(async move { session.serve_browser(ready, channels).await });
            timeout(Duration::from_secs(1), async {
                while !host.active.load(Relaxed) {
                    sleep(Duration::from_millis(2)).await;
                }
            })
            .await
            .unwrap();
            assert_eq!(unsafe { ld_web_change(&mut vault, 0, 4) }, 1);
            vault.web.renew_loopback();
            let mut restored = Vault::decode(&vault.encode()).unwrap();
            assert!(host.refresh_access(&restored));
            sleep(Duration::from_millis(20)).await;
            assert!(!task.is_finished());
            assert_eq!(unsafe { ld_web_change(&mut restored, 0, action) }, 1);
            assert!(host.refresh_access(&restored));
            let result = timeout(Duration::from_secs(1), task)
                .await
                .unwrap()
                .unwrap();
            assert_eq!(result.unwrap_err().to_string(), "浏览器链接已失效");
        }
    }
    #[test]
    fn losses_reduce_the_browser_target_only_after_real_traffic() {
        let mut path = LossControl::default();
        // Encoder recovery has proposed 42 Mbps after a 40 Mbps sample.
        path.sample(1000, Some(0.1));
        assert_eq!(path.limit(40_000, 42_000), 42_000);
        path.sample(500_000, Some(0.08));
        assert_eq!(path.limit(40_000, 42_000), 32_000);
        path.sample(1_000_000, Some(0.035));
        assert_eq!(path.limit(32_000, 34_000), 28_800);
        // Don't count the same report again or override a stricter RTT budget.
        assert_eq!(path.limit(28_800, 20_000), 20_000);
        for k in 3..=6 {
            path.sample(k * 500_000, Some(0.0));
            let proposed = path.limit(20_000, 22_000);
            assert_eq!(proposed, if k < 6 { 20_000 } else { 20_500 });
        }
        for _ in 0..11 {
            assert_eq!(path.limit(20_000, 22_000), 20_500);
        }
        path.sample(4_000_000, Some(f32::NAN));
        assert_eq!(path.limit(20_000, 22_000), 22_000);
        path.sample(4_500_000, Some(0.14));
        assert_eq!(path.limit(40_000, 42_000), 26_000);
        path.sample(5_000_000, Some(0.1));
        assert_eq!(path.limit(2000, 2200), 2000);
    }

    fn packet(kind: u32, x: i32, y: i32) -> Bytes {
        Bytes::from([kind.to_be_bytes(), x.to_be_bytes(), y.to_be_bytes()].concat())
    }

    const LDK1: u32 = 0x4c44_4b31;

    #[test]
    fn browser_target_taps_are_independent_of_physical_mapping_and_reset() {
        for (source, target, physical, remote, mask) in [(2, 1, 224, 227, 8), (1, 2, 227, 224, 1)] {
            for map in [true, false] {
                let opts = keyboard::Options {
                    source,
                    target,
                    map,
                    modern: true,
                    move_files: false,
                };
                let mut kb = Keyboard::default();
                let mut send = |kind, usage, value| {
                    let mut out = Vec::new();
                    decode_input(packet(kind, usage, value), false)
                        .unwrap()
                        .apply(&mut kb, opts, |i| out.push(i));
                    out
                };
                let key = |x, y| Input { kind: 5, x, y };
                // Copy uses Cmd on the Mac layout and Ctrl on Windows.
                let copy = [key(remote, 1), key(6, 1), key(6, 0), key(remote, 0)];
                assert_eq!(send(LDK1, 6, mask), copy);
                // Host-layout Ctrl+Space and Home must stay literal. Both
                // could otherwise become a different cross-platform action.
                assert_eq!(
                    send(LDK1, 44, 1),
                    [key(224, 1), key(44, 1), key(44, 0), key(224, 0)]
                );
                assert_eq!(send(LDK1, 74, 0), [key(74, 1), key(74, 0)]);
                let translated = if map { remote } else { physical };
                assert_eq!(send(5, physical, 1), [key(translated, 1)]);
                assert_eq!(
                    send(LDK1, 64, 2),
                    [
                        key(translated, 0),
                        key(225, 1),
                        key(64, 1),
                        key(64, 0),
                        key(225, 0),
                        key(translated, 1),
                    ]
                );
                assert_eq!(send(5, 6, 1), [key(6, 1)]);
                assert!(send(LDK1, 6, mask).is_empty());
                assert_eq!(
                    send(RESET, 0, 0),
                    [Input {
                        kind: RESET,
                        x: 0,
                        y: 0
                    }]
                );
                assert!(send(5, 6, 0).is_empty());
                assert!(send(5, physical, 0).is_empty());
                assert_eq!(send(LDK1, 6, mask), copy);
                assert_eq!(
                    send(IME, 0, 0),
                    [Input {
                        kind: IME,
                        x: 0,
                        y: 0
                    }]
                );
            }
        }
    }

    #[test]
    fn browser_viewer_input_is_authorized_and_bounded() {
        for valid in [
            packet(1, 65535, 0),
            packet(3, 2, 0),
            packet(4, -120, 120),
            packet(5, 231, 1),
            packet(6, 0, 0),
            packet(7, 0, 0),
            packet(8, 0, 0),
            packet(LDK1, 4, 0),
            packet(LDK1, 223, 15),
        ] {
            assert!(decode_input(valid.clone(), false).is_ok());
            assert!(decode_input(valid, true).is_err());
        }
        for bad in [
            packet(1, 65536, 0),
            packet(3, 0, 1),
            packet(5, -42, 1),
            packet(6, 1, 1),
            packet(7, 1, 0),
            packet(9, 4, 1),
            packet(10, 1, 1),
            packet(11, 0, 120),
            packet(88, 0, 0),
            packet(LDK1, 4, 0).slice(..11),
            Bytes::from_static(b"LDK1\0\0\0\x04\0\0\0\0\0"),
            packet(0x314b_444c, 4, 1),
            Bytes::new(),
        ] {
            assert!(decode_input(bad, false).is_err());
        }
        for usage in [i32::MIN, -1, 0, 1, 2, 3, 224, 231, 232, 260, i32::MAX] {
            assert!(decode_input(packet(LDK1, usage, 0), false).is_err());
        }
        for mask in [i32::MIN, -1, 16, 255, 256, i32::MAX] {
            assert!(decode_input(packet(LDK1, 4, mask), false).is_err());
        }
    }
}
