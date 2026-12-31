//! Rejoin the *already approved* in-memory session. This path never accepts a
//! new login, changes access policy, or reads saved credentials.
use super::*;
use crate::auth;
use tokio::time::sleep;
impl Session {
    fn stamp(&self) -> u32 {
        (self.epoch.elapsed().as_millis() as u32).wrapping_add(1)
    }
    pub(super) fn heard(&self) {
        self.heartbeat.store(self.stamp(), Relaxed);
    }
    pub(super) fn silent_for(&self) -> u32 {
        let heard = self.heartbeat.load(Relaxed);
        if heard == 0 {
            0
        } else {
            self.stamp().wrapping_sub(heard)
        }
    }
    // The ordered video stream can delay an application PONG even though
    // QUIC ACKs and media still arrive. Only shorten the normal heartbeat
    // timeout on a previously responsive path that goes completely silent.
    async fn watch_quic(&self, connection: Option<&quinn::Connection>) -> Result<()> {
        let Some(connection) = connection else {
            return std::future::pending().await;
        };
        let mut received = connection.stats().udp_rx.datagrams;
        let mut progress = Instant::now();
        loop {
            sleep(Duration::from_millis(250)).await;
            let stats = connection.stats();
            if stats.udp_rx.datagrams != received || self.rate.rtt.load(Relaxed) == 0 {
                received = stats.udp_rx.datagrams;
                progress = Instant::now();
                continue;
            }
            // Miss at least three 500 ms heartbeats. Allow another three
            // measured round trips of jitter on slower VPN routes.
            let threshold = Duration::from_millis(1650) + stats.path.rtt * 3;
            if progress.elapsed() >= threshold
                && Duration::from_millis(self.silent_for().into()) >= threshold
            {
                return Err(Interrupted.into());
            }
        }
    }
    async fn prove(&self, w: &mut Wire, secret: &[u8]) -> Result<()> {
        ensure!(w.session_secret.is_some(), "对方不支持重连");
        ensure!(
            w.displays == self.displays.enabled.load(Relaxed)
                && w.compact == self.still.compact()
                && w.indexed == self.still.rgb.indexed(),
            "重连时协商的协议版本不一致"
        );
        // The original authenticated TLS exporter is never sent to the peer.
        // Bind the same mutual proof to this new TLS transport.
        let context = [b"luma-resume-v4".as_slice(), w.binding.as_slice()].concat();
        auth::pair(&mut w.rx, &mut w.tx, self.host, secret, &context).await?;
        if self.host {
            send(&mut w.tx, &self.accepted.load(Relaxed).to_be_bytes()).await?;
            ensure!(w.rx.read_u8().await? == 1, "对端未确认恢复");
        } else {
            let ack = w.rx.read_u32().await?;
            let (n, skipped) = {
                let mut keyboard = self.keyboard.lock().unwrap();
                self.keys.resume_with(ack, || {
                    keyboard.disconnected();
                })?
            };
            self.replayed.store(n as u32, Relaxed);
            self.expired.store(skipped as u32, Relaxed);
            send(&mut w.tx, &[1]).await?;
        }
        Ok(())
    }
    // The single input worker receives this barrier after queued actions
    // but before any resumed operation. The outer recovery timer and Stop
    // still apply if a saturated host cannot accept more input.
    async fn release_host_input(&self) -> Result<()> {
        let reset = Input {
            kind: RESET,
            x: 0,
            y: 0,
        };
        loop {
            match self.media_tx.try_send(Media::Input(reset)) {
                Ok(()) => return Ok(()),
                Err(sync::TrySendError::Disconnected(_)) => bail!("键鼠处理已停止"),
                Err(sync::TrySendError::Full(_)) => self.space.notified().await,
            }
        }
    }
    async fn redial(
        &self,
        peer: &str,
        port: u16,
        secret: &[u8],
        udp: bool,
        socket: Option<crate::udp::Endpoint>,
    ) -> Result<Wire> {
        if self.host && self.flags.load(Relaxed) & VIEW_ONLY == 0 {
            self.release_host_input().await?;
        }
        let mut delay = 90;
        let mut retry_tcp_first = false;
        let target = if peer.trim().is_empty() {
            None
        } else {
            Some(net::parse(peer)?)
        };
        loop {
            self.attempt.fetch_add(1, Relaxed);
            if self.host {
                if let Ok(listener) = net::Listeners::open(
                    port,
                    target,
                    !udp,
                    socket.clone(),
                    self.bind_ip,
                    self.network_mode(),
                ) {
                    loop {
                        let Ok(mut w) = listener.accept().await else {
                            break;
                        };
                        if matches!(
                            timeout(Duration::from_millis(2300), self.prove(&mut w, secret)).await,
                            Ok(Ok(()))
                        ) {
                            w.stop_listening();
                            return Ok(w);
                        }
                    }
                }
            } else {
                let target = target.context("恢复地址不可用")?;
                // Normally UDP keeps a head start. If QUIC can always set up
                // but stalls during the authenticated rejoin, allow TCP the
                // head start for one attempt. Only the selected wire receives
                // the proof and consumes the input journal.
                let tcp_first = std::mem::take(&mut retry_tcp_first);
                let via_udp = async {
                    if tcp_first {
                        sleep(Duration::from_millis(320)).await;
                    }
                    if let Some(ep) = socket.clone() {
                        Wire::reopen(ep, target).await
                    } else {
                        net::dial_udp(target, port, self.preferred).await
                    }
                };
                let via_tcp = async {
                    if udp && !tcp_first {
                        sleep(Duration::from_millis(320)).await;
                    }
                    net::dial_tls(target, port, self.network_mode() == net::Mode::Auto).await
                };
                let until = match self.attempt.load(Relaxed) {
                    1 if udp => 1050,
                    2 if udp => 1400,
                    _ => 2100,
                };
                let candidate = tokio::select! {
                    biased;
                    Ok(w)=via_udp,if udp=>Some(w),
                    Ok(w)=via_tcp, if self.network_mode()!=net::Mode::UdpOnly =>Some(w),
                    _=sleep(Duration::from_millis(until))=>None,
                };
                if let Some(mut w) = candidate {
                    if matches!(
                        timeout(Duration::from_millis(2400), self.prove(&mut w, secret)).await,
                        Ok(Ok(()))
                    ) {
                        return Ok(w);
                    }
                    retry_tcp_first = self.network_mode() != net::Mode::UdpOnly && w.quic.is_some();
                    w.retrying = true;
                }
            }
            sleep(Duration::from_millis(delay)).await;
            delay = (delay * 2).min(1200);
        }
    }
    fn pause_transport(&self) {
        self.recovering.store(true, Relaxed);
        self.active.store(false, Relaxed);
        self.key_needed.store(true, Relaxed);
        self.wait_key.store(true, Relaxed);
        self.attempt.store(0, Relaxed);
        if !self.host {
            let mut keyboard = self.keyboard.lock().unwrap();
            self.keys.pause(keyboard.disconnected());
        }
        self.still.advance(0);
        self.still.drain_chunks();
        self.still.rgb.reset();
        self.screen_meter.reset();
        self.audio.clear();
        self.clipboard.reset_transport();
    }
    fn restart_transport(&self, ch: &mut Channels) {
        while ch.ctrl.try_recv().is_ok() {}
        while ch.video.try_recv().is_ok() {}
        // A decoder may still hold one old output lease. Its release must not
        // issue an ACK for a frame in this transport generation.
        for item in self.credits.lock().unwrap().iter_mut() {
            item.0 = 0
        }
        self.resume_displays();
        self.rate.acked.store(0, Relaxed);
        self.rate.reference_seq.store(0, Relaxed);
        self.rate.repaint_seq.store(0, Relaxed);
        self.rate.transfers.clear();
        self.rate.progress_steps.store(0, Relaxed);
        self.rate.first_percent.store(0, Relaxed);
        self.rate.tcp.reset();
        *self.rate.patches.lock().unwrap() = flow::PatchBudget::default();
        self.rate.sent.store(0, Relaxed);
        self.rate.frames.store(0, Relaxed);
        self.rate.bytes.store(0, Relaxed);
        // The new link has not produced a sample yet. Do not show an old
        // QUIC RTT on TCP or fold stale throughput into its first decision.
        self.rate.fps.store(0, Relaxed);
        self.rate.kbps.store(0, Relaxed);
        self.rate.rtt.store(0, Relaxed);
        self.rate.path_rtt.store(0, Relaxed);
        self.rate.netbird.store(0, Relaxed);
        self.rate.rgb.store(0, Relaxed);
        self.rate.rgb_fps.store(0, Relaxed);
        self.rate.last_frame.store(0, Relaxed);
        self.rate.pressure.store(0, Relaxed);
        self.rate.blocked.store(0, Relaxed);
        self.rate.blocked_ms.store(0, Relaxed);
        self.rate.blocked_slot.store(0, Relaxed);
        self.rate.avg_rtt.store(0, Relaxed);
        self.rate.gap_peak.store(0, Relaxed);
        self.rate.gap_ms.store(0, Relaxed);
        self.key_needed.store(true, Relaxed);
        self.wait_key.store(true, Relaxed);
    }
    pub(super) async fn supervise(
        &self,
        mut w: Wire,
        mut ch: Channels,
        mut settings: Config,
        peer: &str,
        port: u16,
    ) -> Result<()> {
        let mut secret = w.session_secret.take();
        self.modern.store(secret.is_some(), Relaxed);
        self.still.set_compact(w.compact && secret.is_some());
        self.still.rgb.set_indexed(w.indexed && secret.is_some());
        self.displays
            .enabled
            .store(w.displays && secret.is_some(), Relaxed);
        // A temporary TCP fallback is not a request to disable UDP.
        let prefer_udp = if self.preferred {
            w.quic.is_some()
        } else {
            (self.config.flags | settings.flags) & TCP_ONLY == 0
        };
        let mut first = true;
        let negotiated = settings;
        self.stream_fps.store(negotiated.fps, Relaxed);
        loop {
            settings = negotiated;
            if !first {
                self.rejoins.fetch_add(1, Relaxed);
            }
            let udp = w.quic.is_some();
            if !udp && !self.still.supports_tcp(settings) {
                settings.flags &= !SHARP;
            }
            self.rate.transport.store(if udp { 1 } else { 2 }, Relaxed);
            self.rate
                .limit
                .store((settings.fps * 35).div_ceil(1000) + 2, Relaxed);
            self.rate.target.store(settings.mbps * 1000, Relaxed);
            self.flags.store(settings.flags, Relaxed);
            let mut selection = crate::paths::Selection::new(w.paths.clone(), &self.routes);
            selection.configure(self.network_mode() == net::Mode::UdpOnly, w.standby.take());
            let mut routing = Box::pin(selection.run(w.quic.clone(), self.host));
            if self.network_mode() == net::Mode::UdpOnly && w.paths.is_none() {
                let ip = w.peer.ip();
                ensure!(
                    udp && !tokio::task::spawn_blocking(move || crate::overlay::is_relayed(ip))
                        .await?,
                    "对端没有可验证的 UDP 直连线路，请更新两端或切回自动模式"
                );
            }
            if w.paths.is_some() {
                self.report(INFO, "正在双向打洞并比较 UDP 直连线路…", settings);
                tokio::select! {
                    biased;
                    _=self.cancel.notified()=>return Ok(()),
                    r=&mut routing=>return r,
                    _=selection.ready.notified()=>self.peer_udp_only.store(selection.strict(),Relaxed),
                    _=sleep(Duration::from_secs(8))=>bail!(if selection.strict() {"未找到双向可达的线路，当前为仅 UDP 直连"} else {"打洞及备用线路均未收到有效应答，请检查网络"}),
                }
            }
            let files = self
                .files
                .activate(settings.flags & FILES != 0 && secret.is_some(), self.host)?;
            self.to_platform.store(settings.platform, Relaxed);
            self.heard();
            self.active.store(true, Relaxed);
            self.recovering.store(false, Relaxed);
            let endpoint = format!(
                "{} · {} · {}",
                w.peer.ip(),
                crate::lan::path_label(w.peer.ip()),
                if self.stats().route == 4 {
                    "TCP 兜底"
                } else if udp {
                    "UDP / QUIC"
                } else {
                    "TCP / TLS"
                }
            );
            // Native capture picks its pixel format only at startup. Retain
            // RGB capability if a modern session may recover onto QUIC.
            // The active flags also allow negotiated UHD detail on v6 TCP.
            let native = if self.host && first && prefer_udp && secret.is_some() {
                negotiated
            } else {
                settings
            };
            self.report(if first { LIVE } else { RESUMED }, endpoint, native);
            let start = Instant::now();
            let mut pending = Bytes::new();
            let outcome = tokio::select! {
                biased;
                _=self.cancel.notified()=>None,
                r=self.read_loop(&mut w.rx,settings,start)=>Some(r),
                r=self.write_loop(&mut w.tx,&mut ch,start,&mut pending)=>Some(r),
                r=self.meter(settings,w.quic.as_ref())=>Some(r),
                r=&mut routing=>Some(r),
                ()=crate::overlay::observe_route(w.peer.ip(),&self.rate.netbird)=>unreachable!(),
                r=self.watch_quic(w.quic.as_ref()),if secret.is_some() && udp=>Some(r),
                r=self.clipboard_stream(w.quic.as_ref())=>Some(r),
                r=self.paste_after_transfer()=>Some(r),
                r=self.audio.datagrams(self.host,w.quic.as_ref(),settings.flags&AUDIO!=0)=>Some(r),
                r=self.still.run(self.host,w.quic.as_ref(),settings,&self.media_tx,(&self.rate.bytes,&self.rate.target,&self.rate.rtt),self.modern.load(Relaxed).then_some(|seq|self.control(small(RGB_READY,seq))))=>Some(r),
            };
            drop(files);
            drop(routing);
            if matches!(w.quic.as_ref().and_then(|c|c.close_reason()),Some(quinn::ConnectionError::ApplicationClosed(ref a)) if a.error_code==0u32.into())
            {
                return Ok(());
            }
            let error = match outcome {
                Some(Ok(())) => return Ok(()),
                Some(Err(error)) if transport_error(&error) => error,
                local => {
                    // Stop and local failures (e.g. a frozen native decoder)
                    // end this session. Never splice GOODBYE into a frame.
                    // A blocked peer must not hold up local shutdown.
                    if secret.is_some() {
                        let _ = timeout(Duration::from_millis(250), async {
                            w.tx.write_all_buf(&mut pending).await?;
                            send(&mut w.tx, &small(GOODBYE, 0)).await?;
                            if let Some(q) = w.quic.as_ref().filter(|_| w.paths.is_some()) {
                                // flush() only queues QUIC bytes. Let the remote process
                                // GOODBYE on the selected path within the same deadline.
                                let _ = q.closed().await;
                            } else if !udp {
                                // Dropping a TCP socket with unread bytes can
                                // reset it before the peer processes GOODBYE.
                                // Half-close, then drain without dispatching
                                // any further input, within the same deadline.
                                w.tx.shutdown().await?;
                                let mut tail = (&mut w.rx).take(4 * 1024 * 1024);
                                tokio::io::copy(&mut tail, &mut tokio::io::sink()).await?;
                            }
                            Ok::<_, anyhow::Error>(())
                        })
                        .await;
                    }
                    return local.unwrap_or(Ok(()));
                }
            };
            let Some(key) = secret.as_mut() else {
                return Err(error);
            };
            selection.rejoining();
            drop(selection);
            self.pause_transport();
            self.report(RECONNECTING, "连接中断，正在恢复原会话…", settings);
            w.retrying = true;
            let socket = w.recovery_socket();
            drop(w);
            // One finite recovery window. A local stop cancels even a pending handshake.
            w = tokio::select! {
                _=self.cancel.notified()=>return Ok(()),
                r=timeout(Duration::from_secs(30),self.redial(peer,port,key.as_ref(),prefer_udp,socket))=>r.context("重连超时，请检查对端共享状态和网络")??,
            };
            self.restart_transport(&mut ch);
            first = false;
        }
    }
}
fn transport_error(err: &anyhow::Error) -> bool {
    err.is::<std::io::Error>()
        || err.is::<tokio::time::error::Elapsed>()
        || err.is::<quinn::ConnectionError>()
        || err.is::<quinn::ReadError>()
        || err.is::<quinn::WriteError>()
        || err.is::<quinn::ReadExactError>()
        || err.is::<Interrupted>()
        || err.to_string() == "对方已断开"
}
#[derive(Debug)]
pub(super) struct Interrupted;
impl std::fmt::Display for Interrupted {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("对端心跳超时")
    }
}
impl std::error::Error for Interrupted {}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn a_new_transport_never_displays_the_previous_paths_live_rates() {
        let (host, mut channels) = Session::new(true, Config::default());
        host.rate.rtt.store(197, Relaxed);
        host.rate.path_rtt.store(101, Relaxed);
        host.rate.fps.store(28, Relaxed);
        host.rate.kbps.store(1940, Relaxed);
        host.rate.gap_ms.store(216, Relaxed);
        host.rate.blocked_ms.store(290, Relaxed);
        host.rate.drops.store(2, Relaxed);
        host.pause_transport();
        host.restart_transport(&mut channels);
        let s = host.stats();
        assert_eq!(
            (
                s.rtt_ms,
                s.path_rtt_ms,
                s.fps,
                s.kbps,
                s.gap_ms,
                s.blocked_ms
            ),
            (0, 0, 0, 0, 0, 0)
        );
        assert_eq!(s.dropped, 2, "the session total must survive a rejoin");
    }

    #[tokio::test]
    async fn full_host_queue_must_still_release_input_before_redial() {
        let (h, _) = Session::new(true, Config::default());
        let key = Input {
            kind: 5,
            x: 224,
            y: 1,
        };
        while h.media_tx.try_send(Media::Input(key)).is_ok() {}
        let consume = async {
            sleep(Duration::from_millis(15)).await;
            h.media.lock().unwrap().try_recv().unwrap();
            h.space.notify_one();
        };
        h.pause_transport();
        let (released, _) = tokio::join!(h.release_host_input(), consume);
        released.unwrap();
        let last = h.media.lock().unwrap().try_iter().last();
        assert!(matches!(
            last,
            Some(Media::Input(Input { kind: RESET, .. }))
        ));
    }

    async fn loopback_quic() -> (net::Listeners, SocketAddr, Wire, Wire) {
        let bind = std::net::IpAddr::V4(std::net::Ipv4Addr::LOCALHOST);
        let addr = (0..64)
            .find_map(|_| {
                let available = std::net::TcpListener::bind((bind, 0)).ok()?;
                let addr = available.local_addr().ok()?;
                std::net::UdpSocket::bind(addr).ok()?;
                Some(addr)
            })
            .unwrap();
        let listener =
            net::Listeners::with_socket(addr.port(), None, false, None, Some(bind)).unwrap();
        // A QUIC stream is visible to the server only after the first write.
        let (incoming, outgoing) = timeout(Duration::from_secs(3), async {
            tokio::try_join!(
                async {
                    let mut server = listener.accept().await?;
                    assert_eq!(server.rx.read_u8().await?, 1);
                    Ok::<_, anyhow::Error>(server)
                },
                async {
                    let mut client = net::connect_udp(addr, 0).await?;
                    send(&mut client.tx, &[1]).await?;
                    Ok(client)
                }
            )
        })
        .await
        .unwrap()
        .unwrap();
        (listener, addr, incoming, outgoing)
    }

    #[tokio::test]
    async fn a_delayed_pong_with_ongoing_quic_traffic_does_not_force_a_rejoin() {
        let (_listener, _, mut incoming, mut outgoing) = loopback_quic().await;
        let (h, _hc) = Session::new(true, Config::default());
        h.rate.rtt.store(1, Relaxed);
        h.heard();
        let ongoing = async {
            for seq in 1..=10 {
                sleep(Duration::from_millis(215)).await;
                send(&mut outgoing.tx, &[seq]).await.unwrap();
                assert_eq!(incoming.rx.read_u8().await.unwrap(), seq);
            }
        };
        tokio::select! {
            _ = ongoing => assert!(h.silent_for() > 2000),
            r = h.watch_quic(incoming.quic.as_ref()) => panic!("traffic was still arriving: {r:?}"),
            _ = sleep(Duration::from_secs(5)) => panic!("loopback traffic stalled"),
        }
    }

    #[tokio::test]
    async fn udp_only_recovery_never_starts_a_tcp_connection() {
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        let _silent_udp = tokio::net::UdpSocket::bind(addr).await.unwrap();
        let (mut client, _channels) = Session::new(
            false,
            Config {
                flags: UDP_ONLY,
                ..Default::default()
            },
        );
        Arc::get_mut(&mut client).unwrap().preferred = true;
        let destination = addr.to_string();
        tokio::select! {
            _ = listener.accept() => panic!("unexpected TCP on UDP-only reconnect"),
            _ = client.redial(&destination,0,&[8;32],true,None) => panic!("silent UDP should keep retrying"),
            _ = sleep(Duration::from_millis(1700)) => assert!(client.attempt.load(Relaxed) >= 2),
        }
    }
    #[tokio::test]
    async fn a_quic_handshake_that_stalls_during_resume_cannot_starve_tcp() {
        let (listener, addr, mut incoming, mut outgoing) = loopback_quic().await;
        let (h, _hc) = Session::new(true, Config::default());
        let (v, _vc) = Session::new(false, Config::default());
        for (session, wire) in [(&h, &incoming), (&v, &outgoing)] {
            session.displays.enabled.store(wire.displays, Relaxed);
            session.still.set_compact(wire.compact);
            session.still.rgb.set_indexed(wire.indexed);
        }
        let host_secret = incoming.session_secret.take().unwrap();
        let viewer_secret = outgoing.session_secret.take().unwrap();
        drop((incoming, outgoing));
        let target = addr.to_string();
        let impaired_host = async {
            let mut attempts = 0;
            loop {
                let mut candidate = listener.accept().await.unwrap();
                if candidate.quic.is_some() {
                    // QUIC setup works every time but subsequent UDP traffic
                    // stalls. A healthy TCP route must get an opportunity.
                    attempts += 1;
                    sleep(Duration::from_millis(2500)).await;
                    candidate.retrying = true;
                    continue;
                }
                h.prove(&mut candidate, host_secret.as_ref()).await.unwrap();
                return (candidate, attempts);
            }
        };
        let start = Instant::now();
        let ((host, attempts), viewer) = timeout(Duration::from_secs(5), async {
            tokio::join!(
                impaired_host,
                v.redial(&target, 0, viewer_secret.as_ref(), true, None)
            )
        })
        .await
        .expect("a successful UDP handshake hid the healthy TCP route");
        assert!(host.quic.is_none() && viewer.unwrap().quic.is_none());
        assert_eq!(attempts, 1);
        println!(
            "stalled QUIC resume: authenticated TCP after {} ms, {attempts} stalled UDP attempt",
            start.elapsed().as_millis()
        );
    }
}
