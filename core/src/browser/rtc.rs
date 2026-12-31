//! ICE-lite on the authenticated HTTPS path, full ICE on an optional
//! second connection negotiated by the same authorized session.
//! One caller owns the peer. All str0m mutations are synchronously drained
//! before returning, so cancelling next() never loses a packet or event.
mod direct;
mod offer;
mod pace;
#[cfg(test)]
pub(crate) mod tests;

use anyhow::{anyhow, bail, ensure, Context, Result};
use direct::Port;
use std::{
    collections::VecDeque,
    io::ErrorKind,
    net::{IpAddr, Ipv4Addr, SocketAddrV4, UdpSocket},
    sync::Arc,
    time::{Duration, Instant},
};
use str0m::{
    channel::{ChannelId, Reliability},
    format::Codec,
    media::{Frequency, MediaTime, Mid, Pt},
    net::{Protocol, Receive, Transmit},
    Candidate, Event, IceConnectionState, Input, Output, Rtc, RtcConfig,
};

// The largest display directory is 16 bytes plus 16 records of 16 bytes.
// Keep the accepted browser input size unchanged.
const INPUT_LIMIT: usize = 256;
const CHANNEL_LIMIT: usize = 272;
const START_TIMEOUT: Duration = Duration::from_secs(15);
const IDLE_TIMEOUT: Duration = Duration::from_secs(30);

#[derive(Debug)]
pub enum BrowserEvent {
    Connected,
    Writable,
    Input(Vec<u8>),
    Keyframe,
    Metrics {
        rtt: Option<u32>,
        bytes: u64,
        loss: Option<f32>,
    },
    Closed,
}

pub struct RtcPeer {
    rtc: Rtc,
    ports: Vec<Port>,
    read_first: usize,
    route: u32,
    timeout: Instant,
    expires: Instant,
    epoch: Instant,
    video_mid: Mid,
    video_pts: Vec<(u32, Pt)>,
    selected: Option<Pt>,
    video_time: u64,
    audio_track: Option<(Mid, Pt)>,
    audio_time: u64,
    channel: Option<ChannelId>,
    connected: bool,
    closing: bool,
    events: VecDeque<BrowserEvent>,
    pending: VecDeque<Transmit>,
    pacer: pace::Pacer,
    inbox: Box<[u8; 8192]>,
}

impl Drop for RtcPeer {
    fn drop(&mut self) {
        // A local Stop can cancel next() at any await point. Give the
        // browser an immediate SCTP shutdown, RTCP BYE and DTLS close
        // instead of leaving its input channel open until ICE timeout.
        if self.connected && self.rtc.is_alive() {
            self.closing = true;
            self.events.clear();
            self.pending.clear();
            if self.rtc.close().is_ok() {
                let _ = self.drain();
            }
        }
    }
}

impl RtcPeer {
    pub fn accept(raw: &str, local: IpAddr, remote: IpAddr, audio: bool) -> Result<(Self, String)> {
        let (local, remote) = (local.to_canonical(), remote.to_canonical());
        let valid = |ip: IpAddr| {
            !ip.is_unspecified() && !ip.is_multicast() && ip != IpAddr::V4(Ipv4Addr::BROADCAST)
        };
        ensure!(
            valid(local) && valid(remote) && local.is_ipv4() == remote.is_ipv4(),
            "浏览器直连地址无效"
        );
        let offer = offer::parse(raw, audio)?;
        // Keep the production media pool predictable. Unit tests bind only
        // temporary ports and may run alongside a real sharing session.
        let mut port = if cfg!(test) { 0 } else { 49330 };
        let socket = loop {
            match UdpSocket::bind((local, port)) {
                Ok(socket) => break socket,
                Err(e) if e.kind() == ErrorKind::AddrInUse && (49330..49337).contains(&port) => {
                    port += 1
                }
                Err(e) => return Err(e.into()),
            }
        };
        socket.set_nonblocking(true)?;
        Self::build(offer, vec![Port::primary(socket, remote)?], vec![])
    }

    fn build(
        offer: offer::Offer,
        ports: Vec<Port>,
        hints: Vec<SocketAddrV4>,
    ) -> Result<(Self, String)> {
        let now = Instant::now();
        let rtc = RtcConfig::new()
            .set_crypto_provider(Arc::new(str0m::crypto::from_feature_flags()))
            .set_fingerprint_verification(true)
            .set_ice_lite(!ports[0].direct())
            .clear_codecs()
            .enable_h264(true)
            .enable_opus(offer.audio.is_some(), false)
            // Negotiate this optional extension only when the browser offers
            // it. Its actual ID is chosen by the offer, not assumed to be 5.
            .set_extension(5, str0m::rtp::Extension::PlayoutDelay)
            .set_send_buffer_video(3072)
            .set_stats_interval(Some(Duration::from_secs(1)))
            .set_sctp_max_message_size(CHANNEL_LIMIT as u32)
            .set_sctp_max_buffered_amount(64 * 1024)
            .build(now);
        let mut peer = Self {
            rtc,
            ports,
            read_first: 0,
            route: 0,
            timeout: now,
            expires: now + START_TIMEOUT,
            epoch: now,
            video_mid: offer.video,
            video_pts: vec![],
            selected: None,
            video_time: 0,
            audio_track: None,
            audio_time: 0,
            channel: None,
            connected: false,
            closing: false,
            events: VecDeque::new(),
            pending: VecDeque::new(),
            pacer: pace::Pacer::new(now),
            inbox: Box::new([0; 8192]),
        };
        for i in 0..peer.ports.len() {
            let local = peer.ports[i].local;
            peer.rtc
                .add_local_candidate(Candidate::host(local, "udp")?)
                .context("无法添加本机媒体地址")?;
            peer.drain()?;
            if let Some(mapped) = peer.ports[i].mapped() {
                peer.rtc.add_local_candidate(Candidate::server_reflexive(
                    mapped.into(),
                    local,
                    "udp",
                )?);
                peer.drain()?;
            }
        }
        let answer = peer
            .rtc
            .sdp_api()
            .accept_offer(offer.sdp)
            .map_err(|_| anyhow!("浏览器协商不匹配"))?
            .to_sdp_string();
        peer.drain()?;
        let writer = peer
            .rtc
            .writer(offer.video)
            .context("浏览器未提供视频接收轨道")?;
        peer.video_pts = writer
            .payload_params()
            .filter_map(|p| {
                let s = p.spec();
                (s.codec == Codec::H264 && s.format.packetization_mode == Some(1))
                    .then_some((s.format.profile_level_id.unwrap_or(0), p.pt()))
            })
            .collect();
        ensure!(!peer.video_pts.is_empty(), "浏览器需要支持 H.264 分片传输");
        if let Some(mid) = offer.audio {
            let writer = peer.rtc.writer(mid).context("浏览器未提供音频接收轨道")?;
            let pt = writer
                .payload_params()
                .find(|p| p.spec().codec == Codec::Opus)
                .context("浏览器需要支持 Opus")?
                .pt();
            peer.audio_track = Some((mid, pt));
        }
        for &addr in &hints {
            // Rebuild the sanitized endpoint, never reuse remote priorities,
            // related addresses, foundations or arbitrary ICE extensions.
            peer.rtc.add_remote_candidate(Candidate::server_reflexive(
                addr.into(),
                addr.into(),
                "udp",
            )?);
            peer.drain()?;
        }
        if !hints.is_empty() {
            // The ICE timer has no deadline before its first input. Prime
            // it when the caller starts driving this peer, otherwise two
            // filtering NATs could both end up waiting for an inbound packet.
            peer.timeout = now;
        }
        Ok((peer, answer))
    }

    fn on_event(&mut self, event: Event) -> Result<()> {
        if self.closing {
            return Ok(());
        }
        match event {
            Event::Connected => self.connected = true,
            Event::ChannelOpen(id, label) => {
                ensure!(
                    self.channel.is_none() && label == "input",
                    "浏览器输入通道无效"
                );
                let channel = self.rtc.channel(id).context("浏览器输入通道不可用")?;
                let config = channel.config().context("必须协商浏览器输入通道")?;
                ensure!(
                    config.ordered && config.reliability == Reliability::Reliable,
                    "需要有序可靠的输入通道"
                );
                self.channel = Some(id);
            }
            Event::ChannelData(data)
                if self.connected
                    && self.channel == Some(data.id)
                    && data.binary
                    && (1..=INPUT_LIMIT).contains(&data.data.len()) =>
            {
                if self.ports[0].direct() {
                    // Only verified, ordered DTLS/SCTP input extends a direct
                    // session. The browser sends regular PING even when idle.
                    self.expires = Instant::now() + IDLE_TIMEOUT;
                }
                if data.data.len() == 8 && data.data.starts_with(b"LDT1") {
                    self.pacer.echo(Instant::now(), &data.data);
                    return Ok(());
                }
                self.events.push_back(BrowserEvent::Input(data.data));
                return Ok(());
            }
            Event::KeyframeRequest(k) if k.mid == self.video_mid => {
                if !self
                    .events
                    .iter()
                    .any(|e| matches!(e, BrowserEvent::Keyframe))
                {
                    self.events.push_back(BrowserEvent::Keyframe);
                }
                return Ok(());
            }
            Event::PeerStats(s) => {
                self.events.push_back(BrowserEvent::Metrics {
                    rtt: s.rtt.map(|r| r.as_millis().clamp(1, 9999) as u32),
                    bytes: s.bytes_tx,
                    loss: s.egress_loss_fraction,
                });
                return Ok(());
            }
            Event::Closed
            | Event::IceConnectionStateChange(IceConnectionState::Disconnected)
            | Event::ChannelClose(_) => {
                self.closing = true;
                self.events.clear();
                return Ok(());
            }
            _ => return Ok(()),
        }
        if self.connected && self.channel.is_some() {
            self.expires = Instant::now() + IDLE_TIMEOUT;
            self.events.push_back(BrowserEvent::Connected);
        }
        Ok(())
    }

    // The session stops dequeuing video until this frame has left the
    // socket. Inputs, feedback and control messages keep being serviced.
    pub fn writable(&self) -> bool {
        self.pending.is_empty()
    }

    // The standby path must not drain a stale frame or resume an old
    // prediction chain. Never discard a queued control datagram.
    pub fn clear_media(&mut self) {
        self.pending.retain(|tx| !pace::is_rtp(&tx.contents));
        self.selected = None;
    }

    fn transmit(&mut self, tx: &Transmit) -> Result<bool> {
        ensure!(tx.proto == Protocol::Udp, "浏览器直连协议发生变化");
        let port = self
            .ports
            .iter_mut()
            .find(|p| p.local == tx.source)
            .context("浏览器直连地址发生变化")?;
        let Some(route) = port.outgoing(tx, self.epoch.elapsed())? else {
            // Full ICE may pair every local candidate with every remote.
            // Suppress checks outside this socket's authorized scope.
            return Ok(true);
        };
        let deadline = if pace::is_rtp(&tx.contents) {
            let Some(until) = self.pacer.permit(Instant::now(), tx.contents.len()) else {
                return Ok(false);
            };
            Some(until)
        } else {
            None
        };
        match port.socket().send_to(&tx.contents, tx.destination) {
            Ok(n) => {
                ensure!(n == tx.contents.len(), "浏览器媒体发送不完整");
                port.sent(tx);
                if route != 0 {
                    self.route = route;
                }
                if let Some(until) = deadline {
                    self.pacer.commit(until, tx.contents.len())
                }
                Ok(true)
            }
            // A failed ICE check on an alternate adapter must not stall or
            // tear down a different working pair. ICE schedules its own
            // retries. DTLS, media and primary-path errors still propagate.
            Err(_) if port.direct() && route == 0 => Ok(true),
            Err(e)
                if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::Interrupted)
                    || matches!(e.raw_os_error(), Some(55 | 10055 | 105)) =>
            {
                Ok(false)
            }
            // Losing the selected adapter is a path failure, including
            // when a write detects it before recv_from. Let the route
            // owner recover on its next poll. Protocol violations above
            // and explicit local shutdown retain their original semantics.
            Err(_) => {
                self.closing = true;
                self.pending.clear();
                self.events.clear();
                Ok(true)
            }
        }
    }

    fn drain(&mut self) -> Result<()> {
        loop {
            match self.rtc.poll_output()? {
                Output::Timeout(at) => {
                    self.timeout = at;
                    return Ok(());
                }
                Output::Transmit(tx) => {
                    if (!self.pending.is_empty() && pace::is_rtp(&tx.contents))
                        || !self.transmit(&tx)?
                    {
                        // One 8 MiB access unit, packet headers and bounded retransmits.
                        ensure!(self.pending.len() < 10_000, "浏览器网络发送停滞");
                        self.pending.push_back(tx);
                    }
                }
                Output::Event(e) => {
                    ensure!(self.events.len() < 512, "浏览器事件队列已满");
                    self.on_event(e)?;
                }
            }
        }
    }

    fn probe(&mut self, now: Instant) -> Result<()> {
        let Some(mark) = self.pacer.probe(now) else {
            return Ok(());
        };
        let Some(mut channel) = self.channel.and_then(|id| self.rtc.channel(id)) else {
            return Ok(());
        };
        if channel.buffered_amount() < 1024 && channel.write(true, &mark)? {
            self.drain()?;
        }
        Ok(())
    }

    pub async fn next(&mut self) -> Result<BrowserEvent> {
        // Register with Tokio lazily so the HTTPS handler may prepare SDP
        // on a blocking worker. The send side never blocks a media producer.
        for port in &mut self.ports {
            port.register()?;
        }
        loop {
            let now = Instant::now();
            if !self.pending.is_empty() && self.video_time > 0 && !self.closing {
                self.probe(now)?;
            }
            while let Some(tx) = self.pending.pop_front() {
                if !self.transmit(&tx)? {
                    self.pending.push_front(tx);
                    break;
                }
                if self.closing {
                    return Ok(BrowserEvent::Closed);
                }
                if self.pending.is_empty() {
                    return Ok(BrowserEvent::Writable);
                }
            }
            if self.closing || !self.rtc.is_alive() || now >= self.expires {
                self.closing = true;
                return Ok(BrowserEvent::Closed);
            }
            if let Some(event) = self.events.pop_front() {
                return Ok(event);
            }
            if self.timeout <= now {
                self.rtc.handle_input(Input::Timeout(now))?;
                self.drain()?;
                continue;
            }
            let mut wake = self.timeout.min(self.expires);
            if !self.pending.is_empty() {
                wake = wake.min(now + Duration::from_millis(1))
            }
            // recv_from and sleep_until are cancellation safe. From a
            // successful receive through drain() there is no suspension.
            let read = tokio::select! {
                packet=Port::recv(&self.ports, self.read_first, &mut *self.inbox)=>packet,
                _=tokio::time::sleep_until(wake.into())=>continue,
            };
            let (index, len, source) = match read {
                Ok(p) => p,
                Err(e)
                    if matches!(
                        e.kind(),
                        ErrorKind::ConnectionReset
                            | ErrorKind::ConnectionRefused
                            | ErrorKind::Interrupted
                    ) =>
                {
                    continue
                }
                Err(e) => return Err(e.into()),
            };
            self.read_first = (index + 1) % self.ports.len();
            let port = &mut self.ports[index];
            if len == self.inbox.len()
                || !port.incoming(source, &self.inbox[..len], self.epoch.elapsed())
            {
                continue;
            }
            let Ok(receive) = Receive::new(Protocol::Udp, source, port.local, &self.inbox[..len])
            else {
                continue;
            };
            let now = Instant::now();
            let input = Input::Receive(now, receive);
            if !self.rtc.accepts(&input) {
                continue;
            }
            port.accepted(source, &self.inbox[..len]);
            self.rtc.handle_input(input)?;
            if !port.direct() && self.connected && self.channel.is_some() {
                self.expires = now + IDLE_TIMEOUT;
            }
            self.drain()?;
        }
    }

    pub fn video(&mut self, annex_b: &[u8], key: bool, target: u32) -> Result<()> {
        self.pacer.rate(target, self.video_time == 0);
        if !self.connected || self.channel.is_none() || self.closing {
            return Ok(());
        }
        ensure!(
            (4..=8 * 1024 * 1024).contains(&annex_b.len())
                && (annex_b.starts_with(&[0, 0, 1]) || annex_b.starts_with(&[0, 0, 0, 1])),
            "无效的 H.264 画面"
        );
        if key {
            // Pick the negotiated packetization-mode=1 profile matching
            // the picture's SPS, including baseline constraint bits.
            let profile = annex_b
                .windows(7)
                .find(|s| s.starts_with(&[0, 0, 1]) && s[3] & 31 == 7)
                .map(|s| u16::from_be_bytes([s[4], s[5]]) as u32);
            self.selected = self
                .video_pts
                .iter()
                .max_by_key(|(p, _)| {
                    if Some(*p >> 8) == profile {
                        3
                    } else if Some(*p >> 16) == profile.map(|x| x >> 8) {
                        2
                    } else {
                        u8::from(*p == 0x42e01f)
                    }
                })
                .map(|(_, pt)| *pt);
        }
        let Some(pt) = self.selected else {
            return Ok(());
        };
        let now = Instant::now();
        self.probe(now)?;
        let ticks = (now.duration_since(self.epoch).as_micros() * 90 / 1000) as u64;
        self.video_time = ticks.max(self.video_time + 1);
        let writer = self
            .rtc
            .writer(self.video_mid)
            .context("浏览器视频通道已关闭")?;
        // The video is interactive. Do not add a smooth-playback queue
        // after a burst, even on browsers without the JS delay hints.
        let zero = MediaTime::from_90khz(0);
        writer.playout_delay(zero, zero).write(
            pt,
            now,
            MediaTime::from_90khz(self.video_time),
            annex_b,
        )?;
        self.drain()
    }

    pub fn audio(&mut self, opus: &[u8]) -> Result<()> {
        let Some((mid, pt)) = self.audio_track else {
            return Ok(());
        };
        if !self.connected || self.channel.is_none() || self.closing {
            return Ok(());
        }
        ensure!((1..=1275).contains(&opus.len()), "无效的 Opus 音频");
        let now = Instant::now();
        let ticks = (now.duration_since(self.epoch).as_micros() * 48 / 1000) as u64;
        if self.audio_time == 0 || ticks > self.audio_time + 4800 {
            self.audio_time = ticks;
        }
        let writer = self.rtc.writer(mid).context("浏览器音频通道已关闭")?;
        writer.write(
            pt,
            now,
            MediaTime::new(self.audio_time, Frequency::FORTY_EIGHT_KHZ),
            opus,
        )?;
        self.audio_time += 480;
        self.drain()
    }

    pub fn video_stamp(&self) -> u32 {
        self.video_time as u32
    }

    // A stationary picture is optional. Never let it displace PONG or BYE.
    pub fn try_detail(&mut self, data: &[u8]) -> Result<bool> {
        if !self.pending.is_empty() || self.closing || self.channel.is_none() {
            return Ok(false);
        }
        let Some(mut channel) = self.channel.and_then(|id| self.rtc.channel(id)) else {
            return Ok(false);
        };
        if channel.buffered_amount() > 32 * 1024 || !channel.write(true, data)? {
            return Ok(false);
        }
        self.drain()?;
        Ok(true)
    }

    pub fn send(&mut self, payload: &[u8]) -> Result<()> {
        ensure!(
            (1..=CHANNEL_LIMIT).contains(&payload.len()),
            "浏览器控制消息过长"
        );
        let id = self.channel.context("浏览器输入通道未建立")?;
        let mut channel = self.rtc.channel(id).context("浏览器输入通道已关闭")?;
        ensure!(channel.write(true, payload)?, "浏览器控制消息积压");
        self.drain()
    }
}
