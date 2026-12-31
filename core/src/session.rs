mod browser;
pub(crate) mod displays;
mod flow;
mod inbox;
mod resume;
mod screen_meter;
use crate::{
    access::{Device, HostAccess, Policy, Vault, REQUEST, TRUSTED},
    browser::http::{Gateway, PORT as HTTPS_PORT},
    exchange::{Assembly, Audio, Clipboard},
    net::{self, Wire},
    protocol::*,
};
use anyhow::{anyhow, bail, ensure, Context, Result};
use bytes::{Buf, Bytes};
use std::{
    collections::VecDeque,
    net::SocketAddr,
    sync::{
        atomic::{AtomicBool, AtomicU32, Ordering::Relaxed},
        mpsc as sync, Arc, OnceLock,
    },
    time::{Duration, Instant},
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    sync::{mpsc, Notify, RwLock, Semaphore},
    time::{interval, timeout, MissedTickBehavior},
};

pub struct Event {
    pub kind: u32,
    pub config: Config,
    pub text: String,
}
#[derive(Default, Copy, Clone)]
#[repr(C)]
pub struct Stats {
    pub rtt_ms: u32,
    pub fps: u32,
    pub kbps: u32,
    pub target_kbps: u32,
    pub dropped: u32,
    pub transport: u32,
    pub pending: u32,
    pub window: u32,
    pub blocked_ms: u32,
    pub gap_ms: u32,
    pub silence_ms: u32,
    pub recovering: u32,
    pub attempt: u32,
    pub replayed: u32,
    pub expired: u32,
    pub modern: u32,
    pub rejoins: u32,
    pub viewer_fps: u32,
    pub viewer_generated: u32,
    pub viewer_decoded: u32,
    pub viewer_work_us: u32,
    pub path_rtt_ms: u32,
    pub netbird: u32,
    pub rgb_fps: u32,
    pub first_percent: u32,
    pub detail_version: u32,
    pub route: u32,
    pub routes: u32,
    pub switches: u32,
    pub origin_rtt_us: u32,
    pub route_rtt_us: u32,
}

#[derive(Default)]
struct Rate {
    tcp: flow::TcpMeter,
    patches: std::sync::Mutex<flow::PatchBudget>,
    rtt: AtomicU32,
    path_rtt: AtomicU32,
    netbird: AtomicU32,
    rgb: AtomicU32,
    rgb_fps: AtomicU32,
    fps: AtomicU32,
    kbps: AtomicU32,
    target: AtomicU32,
    drops: AtomicU32,
    transport: AtomicU32,
    bytes: AtomicU32,
    frames: AtomicU32,
    sent: AtomicU32,
    acked: AtomicU32,
    reference_seq: AtomicU32,
    repaint_seq: AtomicU32,
    transfers: flow::Transfers,
    progress_steps: AtomicU32,
    first_percent: AtomicU32,
    limit: AtomicU32,
    blocked: AtomicU32,
    blocked_slot: AtomicU32,
    blocked_ms: AtomicU32,
    avg_rtt: AtomicU32,
    pressure: AtomicU32,
    gap_ms: AtomicU32,
    gap_peak: AtomicU32,
    last_frame: AtomicU32,
}
impl Rate {
    // A large video or RGB picture can exceed the ordinary single-packet
    // deadline. Continue that same I/O only after verified partial delivery.
    // The independent heartbeat still expires after 3.2 s without progress.
    async fn packet_timeout<F: std::future::Future>(
        &self,
        normal: Duration,
        video: bool,
        io: F,
    ) -> Result<F::Output, tokio::time::error::Elapsed> {
        let before = self.progress_steps.load(Relaxed);
        tokio::pin!(io);
        match timeout(normal, &mut io).await {
            Err(_) if video && self.progress_steps.load(Relaxed) != before => {
                timeout(Duration::from_secs(28).saturating_sub(normal), io).await
            }
            result => result,
        }
    }
    fn frame_progress(&self, seq: u32, received: u32, total: u32) {
        self.progress_steps.fetch_add(1, Relaxed);
        if seq != 1 {
            return;
        }
        self.first_percent
            .store((received * 100 / total).clamp(1, 99), Relaxed);
    }
    fn stats(&self) -> Stats {
        Stats {
            rtt_ms: self.rtt.load(Relaxed),
            path_rtt_ms: self.path_rtt.load(Relaxed),
            netbird: self.netbird.load(Relaxed),
            rgb_fps: self.rgb_fps.load(Relaxed),
            first_percent: self.first_percent.load(Relaxed),
            fps: self.fps.load(Relaxed),
            kbps: self.kbps.load(Relaxed),
            target_kbps: self.target.load(Relaxed),
            dropped: self.drops.load(Relaxed),
            transport: self.transport.load(Relaxed),
            pending: self
                .sent
                .load(Relaxed)
                .wrapping_sub(self.acked.load(Relaxed))
                .min(64),
            window: self.limit.load(Relaxed),
            blocked_ms: self.blocked_ms.load(Relaxed),
            gap_ms: self.gap_ms.load(Relaxed),
            ..Default::default()
        }
    }
    fn count(&self, len: usize, elapsed: Duration, codec: u32) {
        if matches!(codec, crate::desktop::RGB | crate::desktop::RGB_FIRST) {
            self.rgb.fetch_add(1, Relaxed);
        }
        let now = (elapsed.as_millis() as u32).wrapping_add(1);
        let prev = self.last_frame.swap(now, Relaxed);
        if prev != 0 {
            self.gap_peak.fetch_max(now.wrapping_sub(prev), Relaxed);
        }
        self.bytes.fetch_add(len as u32, Relaxed);
        self.frames.fetch_add(1, Relaxed);
    }
    fn sample(&self, elapsed: u32) -> u32 {
        let n = self.frames.swap(0, Relaxed);
        self.rgb_fps
            .store(self.rgb.swap(0, Relaxed) * 1000 / elapsed.max(1), Relaxed);
        self.fps.store(n * 1000 / elapsed.max(1), Relaxed);
        self.kbps.store(
            ((self.bytes.swap(0, Relaxed) as u64) * 8 / (elapsed.max(1) as u64)) as u32,
            Relaxed,
        );
        self.gap_ms.store(self.gap_peak.swap(0, Relaxed), Relaxed);
        // Count distinct 10 ms slices, not calls. The same stall may be
        // polled hundreds of times by an asynchronous hardware encoder.
        let blocked = self
            .blocked
            .swap(0, Relaxed)
            .saturating_mul(10)
            .min(elapsed);
        self.blocked_ms.store(blocked, Relaxed);
        blocked
    }
    fn update(&self, config: Config, elapsed: u32, min_rtt: &mut u32) {
        let blocked = self.sample(elapsed);
        let rtt = self.rtt.load(Relaxed);
        if rtt > 0 {
            *min_rtt = (*min_rtt).min(rtt)
        }
        // Keep enough credits for the measured round trip, with a strict
        // cap on the extra queue. A path with an 8 ms minimum and ~47 ms
        // normal RTT needs more than three credits at 60 Hz.
        let base = (*min_rtt).min(180);
        let sample = if rtt == 0 { 20 } else { rtt.min(200) };
        let prev = self.avg_rtt.load(Relaxed);
        let smoothed = if prev == 0 {
            sample
        } else {
            (prev * 2 + sample + 1) / 3
        };
        self.avg_rtt.store(smoothed, Relaxed);
        let budget = smoothed.min(base + 45);
        let window = (config.fps * budget).div_ceil(1000) + 2;
        // RTP consumes a credit when handed to the packetizer. It already
        // holds the picture being paced, so a network RTT's worth of extra
        // compressed frames here would only increase interaction latency.
        let window = if self.transport.load(Relaxed) == 3 {
            1
        } else {
            window.clamp(3, 26)
        };
        self.limit.store(window, Relaxed);
        if config.flags & ADAPTIVE != 0 {
            // A browser credit also accounts for intentional packet spacing.
            // Browser rate control has real RTCP loss feedback in addition
            // to RTT. Counting this wait as congestion feeds back on itself.
            let ratio = if self.transport.load(Relaxed) == 3 {
                0
            } else {
                blocked.saturating_mul(100) / elapsed.max(1)
            };
            let heavy = rtt > base + 85 || ratio >= 22 || (ratio >= 12 && rtt > base + 25);
            let growing = ratio >= 7 || (ratio >= 3 && rtt > base + 40);
            let sustained = if growing || heavy {
                self.pressure.fetch_add(1, Relaxed) >= 1
            } else {
                self.pressure.store(0, Relaxed);
                false
            };
            let cap = config.mbps * 1000;
            let current = self.target.load(Relaxed);
            let next = if heavy {
                (current * 82 / 100).max(2000)
            } else if sustained {
                (current * 91 / 100).max(2000)
            } else if growing {
                current
            } else {
                (current + cap / 16).min(cap)
            };
            self.target.store(next, Relaxed);
        }
    }
}

// A quiet desktop has no outstanding credit and may stay quiet indefinitely.
// Only a specific picture stuck at the head of the native queue can time out.
#[derive(Default)]
struct DecoderWatch {
    head: Option<(u32, Instant)>,
    requested: bool,
}
impl DecoderWatch {
    fn tick(&mut self, viewer: &Session, now: Instant) -> Result<()> {
        let front = viewer.credits.lock().unwrap().front().copied();
        let Some((seq, _)) = front else {
            self.head = None;
            return Ok(());
        };
        let since = match self.head {
            Some((previous, since)) if previous == seq => since,
            _ => {
                self.head = Some((seq, now));
                self.requested = false;
                return Ok(());
            }
        };
        let age = now.saturating_duration_since(since);
        if !self.requested && age >= Duration::from_secs(2) {
            // The next available credit should refresh the reference chain.
            viewer.request_key();
            self.requested = true;
        } else if age >= Duration::from_secs(7) {
            if seq == 1 {
                bail!("本机视频解码器启动超时，请重新连接");
            }
            bail!("本机视频解码停止响应，请重新连接");
        }
        Ok(())
    }
}

pub struct Session {
    pub cancel: Notify,
    pub space: Notify,
    // A slot is reserved before handing a picture to the native thread.
    // true means that picture was discarded and has no native lease.
    credits: std::sync::Mutex<VecDeque<(u32, bool)>>,
    pub still: crate::still::StillPipe,
    pub approved: Notify,
    pub grant: AtomicBool,
    // A native attempt holds a read lock from transport handshake through
    // admission. The UI can reserve the listener only with exclusive access.
    admission: RwLock<bool>,
    // A browser offer temporarily reserves this slot. Native approval
    // and either established session close it for the rest of the share.
    web_slot: Arc<Semaphore>,
    pub(crate) web_activity: Arc<crate::browser::http::Activity>,
    pub policy: Policy,
    host_access: OnceLock<HostAccess>,
    pub enrolled: std::sync::Mutex<Option<Device>>,
    pub audio: Audio,
    pub clipboard: Clipboard,
    pub files: crate::files::Files,
    pub active: AtomicBool,
    pub done: AtomicBool,
    pub host: bool,
    pub bind_ip: Option<std::net::IpAddr>,
    preferred: bool,
    peer_udp_only: AtomicBool,
    routes: crate::paths::Metrics,
    pub config: Config,
    pub events: std::sync::Mutex<sync::Receiver<Event>>,
    pub(crate) media: std::sync::Mutex<inbox::Inbox>,
    events_tx: sync::Sender<Event>,
    media_tx: sync::SyncSender<Media>,
    ctrl: mpsc::Sender<Bytes>,
    video: mpsc::Sender<Bytes>,
    rate: Rate,
    screen_meter: screen_meter::ScreenMeter,
    displays: displays::Displays,
    epoch: Instant,
    to_platform: AtomicU32,
    flags: AtomicU32,
    key_needed: AtomicBool,
    wait_key: AtomicBool,
    keys: crate::input_queue::Queue,
    keyboard: std::sync::Mutex<crate::keyboard::Keyboard>,
    modern: AtomicBool,
    rejoins: AtomicU32,
    stream_fps: AtomicU32,
    recovering: AtomicBool,
    accepted: AtomicU32,
    receipt: Notify,
    heartbeat: AtomicU32,
    attempt: AtomicU32,
    replayed: AtomicU32,
    expired: AtomicU32,
}
pub struct Channels {
    ctrl: mpsc::Receiver<Bytes>,
    video: mpsc::Receiver<Bytes>,
}
impl Session {
    pub fn install_policy(&mut self, policy: Policy) {
        if self.host {
            // Do not retain the original password or browser keys on the
            // host after a new vault has superseded them.
            self.host_access = OnceLock::from(HostAccess::new(&policy.vault));
        } else {
            self.policy = policy;
        }
    }
    fn access(&self) -> &HostAccess {
        self.host_access
            .get_or_init(|| HostAccess::new(&self.policy.vault))
    }
    pub fn refresh_access(&self, vault: &Vault) -> bool {
        if !self.host || self.done.load(Relaxed) {
            return false;
        }
        // A host grant may have been issued but still be waiting in the
        // native event queue. Never carry it across a password change.
        let access = self.access();
        let mut grant = self.enrolled.lock().unwrap();
        if !access.matches_issuer(vault) {
            grant.take();
        }
        access.publish(vault);
        true
    }
    pub fn enroll(&self, vault: &mut Vault) -> bool {
        let mut grant = self.enrolled.lock().unwrap();
        let Some(device) = grant.take() else {
            return false;
        };
        // Also check the actual destination. A save can precede the call
        // that publishes this vault to the worker.
        (!self.host || self.access().matches_issuer(vault)) && vault.add(device).is_ok()
    }
    pub fn prepare_rebind(&self) -> bool {
        if !self.host || self.done.load(Relaxed) {
            return false;
        }
        let Ok(mut enabled) = self.admission.try_write() else {
            return false;
        };
        if !*enabled {
            return false;
        }
        // An accepted browser offer owns the permit until ICE finishes.
        // Either live session, including recovery, has closed it for good.
        let Ok(_web) = self.web_slot.try_acquire() else {
            return false;
        };
        *enabled = false;
        self.web_slot.close();
        true
    }
    pub fn new(host: bool, config: Config) -> (Arc<Self>, Channels) {
        let (events_tx, events) = sync::channel();
        let (media_tx, media) = sync::sync_channel(if host { 512 } else { inbox::VIDEO_SLOTS });
        let (ctrl, ctrl_rx) = mpsc::channel(512);
        // Two encoded frames, plus a directory slot ordered with the video.
        let (video, video_rx) = mpsc::channel(3);
        let state = Arc::new(Self {
            cancel: Notify::new(),
            space: Notify::new(),
            credits: VecDeque::with_capacity(8).into(),
            still: crate::still::StillPipe::new(),
            approved: Notify::new(),
            grant: false.into(),
            admission: RwLock::new(false),
            web_slot: Arc::new(Semaphore::new(1)),
            web_activity: Arc::default(),
            policy: Policy::default(),
            host_access: OnceLock::new(),
            enrolled: None.into(),
            audio: Audio::default(),
            clipboard: Clipboard::default(),
            files: Default::default(),
            active: false.into(),
            done: false.into(),
            host,
            bind_ip: None,
            preferred: false,
            peer_udp_only: AtomicBool::new(false),
            routes: Default::default(),
            config,
            events: events.into(),
            media: inbox::Inbox::new(media).into(),
            events_tx,
            media_tx,
            ctrl,
            video,
            rate: Rate::default(),
            screen_meter: screen_meter::ScreenMeter::default(),
            displays: Default::default(),
            epoch: Instant::now(),
            to_platform: 0.into(),
            flags: 0.into(),
            key_needed: true.into(),
            wait_key: true.into(),
            keys: Default::default(),
            keyboard: Default::default(),
            modern: false.into(),
            rejoins: 0.into(),
            stream_fps: config.fps.into(),
            recovering: false.into(),
            accepted: 0.into(),
            receipt: Notify::new(),
            heartbeat: 0.into(),
            attempt: 0.into(),
            replayed: 0.into(),
            expired: 0.into(),
        });
        (
            state,
            Channels {
                ctrl: ctrl_rx,
                video: video_rx,
            },
        )
    }
    pub fn presentation(&self, kind: u32, us: u32) {
        if self.active.load(Relaxed) && !self.host {
            self.screen_meter.record(kind, us);
        }
    }
    pub fn stats(&self) -> Stats {
        let mut result = Stats {
            silence_ms: self.silent_for(),
            recovering: self.recovering.load(Relaxed) as u32,
            attempt: self.attempt.load(Relaxed),
            replayed: self.replayed.load(Relaxed),
            expired: self.expired.load(Relaxed),
            modern: self.modern.load(Relaxed) as u32,
            detail_version: if self.still.rgb.indexed() {
                7
            } else if self.still.compact() {
                6
            } else {
                0
            },
            rejoins: self.rejoins.load(Relaxed),
            ..self.rate.stats()
        };
        self.screen_meter.add_to(&mut result);
        self.routes.add_to(&mut result);
        result
    }
    pub fn report(&self, kind: u32, text: impl Into<String>, config: Config) {
        let _ = self.events_tx.send(Event {
            kind,
            text: text.into(),
            config,
        });
    }
    fn control(&self, b: Bytes) {
        if self.ctrl.try_send(b).is_err() {
            self.cancel.notify_one()
        }
    }
    fn keyboard_options(&self) -> crate::keyboard::Options {
        crate::keyboard::Options {
            source: self.config.platform,
            target: self.to_platform.load(Relaxed),
            map: self.flags.load(Relaxed) & MAP != 0,
            modern: self.modern.load(Relaxed),
            move_files: false,
        }
    }
    pub(crate) fn send_paste(&self) -> bool {
        let mut keyboard = self.keyboard.lock().unwrap();
        if self.host
            || !self.active.load(Relaxed)
            || self.recovering.load(Relaxed)
            || self.displays.blocked.load(Relaxed)
            || self.flags.load(Relaxed) & (VIEW_ONLY | CLIP) != CLIP
            || !(self.files.consume_paste() || self.clipboard.consume_paste())
        {
            return false;
        }
        let mut options = self.keyboard_options();
        options.move_files = self.files.cut_selected();
        keyboard.paste(options, |i| self.keys.push(i))
    }
    // No waiting on the UI or input thread. Once a local snapshot has been
    // processed, use the normal transfer + native write acknowledgement path.
    pub fn observe_clipboard(&self, stamp: u32, offered: bool) {
        self.finish_clipboard_poll(stamp, offered, None);
    }
    pub fn observe_mirrored_clipboard(&self, previous: u32, stamp: u32) {
        self.finish_clipboard_poll(stamp, true, Some(previous));
    }
    fn finish_clipboard_poll(&self, stamp: u32, offered: bool, peer_start: Option<u32>) {
        if self.host {
            return;
        }
        let mut keyboard = self.keyboard.lock().unwrap();
        if !self.clipboard.observed(stamp, peer_start)
            || !offered
            || !self.active.load(Relaxed)
            || self.recovering.load(Relaxed)
            || self.displays.blocked.load(Relaxed)
            || self.flags.load(Relaxed) & (VIEW_ONLY | CLIP) != CLIP
            || (peer_start.is_none() && self.intercept_paste())
        {
            return;
        }
        // A mirrored copy is already available on the remote machine.
        // A local text can also be acknowledged before the worker reports
        // completion of the local read.
        if peer_start.is_some() || self.files.selection_written() || self.clipboard.written() {
            keyboard.paste(self.keyboard_options(), |i| self.keys.push(i));
        }
    }
    pub fn input(&self, input: Input) {
        self.input_at(input, None);
    }
    pub fn input_at(&self, input: Input, stamp: Option<u32>) {
        if self.host
            || (!self.active.load(Relaxed) && !self.recovering.load(Relaxed))
            || !crate::keyboard::valid_viewer_input(input)
        {
            return;
        }
        let flags = self.flags.load(Relaxed);
        if flags & VIEW_ONLY != 0 {
            return;
        }
        let mut keyboard = self.keyboard.lock().unwrap();
        if self.displays.blocked.load(Relaxed) {
            return;
        }
        if !keyboard.consumed_repeat(input) {
            self.files.observe(input);
            if !matches!(input.kind, 1 | 2) && !(input.kind == 5 && input.y == 0) {
                self.clipboard.cancel_paste();
            }
        }
        let mut options = self.keyboard_options();
        if input.kind == 5
            && input.x == 25
            && input.y != 0
            && flags & FILES != 0
            && options.source == 1
        {
            options.move_files = self.files.cut_selected();
        }
        keyboard.process(
            input,
            options,
            |i| self.keys.push(i),
            || {
                (flags & CLIP != 0 && stamp.is_some_and(|n| self.clipboard.defer_native(n)))
                    || self.intercept_paste()
            },
        );
    }
    fn peer_copy_applied(&self) {
        if self.host {
            // A host clipboard write also invalidates any local cut ticket.
            self.files.supersede_outgoing();
        } else {
            // A native write from the peer deliberately skips the local
            // clipboard watcher to avoid echoing it. Retire the older
            // selection here so Ctrl+V cannot send stale files or wait
            // for an obsolete write. Serialize with input and late ACKs.
            let _keyboard = self.keyboard.lock().unwrap();
            self.clipboard.supersede();
            self.files.supersede_outgoing();
        }
    }
    pub fn file_finished(&self, seq: u32, ok: bool) {
        self.file_finished_at(seq, ok, 0);
    }
    pub fn file_finished_at(&self, seq: u32, ok: bool, stamp: u64) {
        if ok && self.feature(FILES) {
            self.peer_copy_applied();
        }
        self.files.written_at(seq, ok, stamp);
    }
    pub fn copy_finished(&self, seq: u32, ok: bool) {
        if self.feature(CLIP) {
            if ok {
                self.clipboard.local_write();
                self.peer_copy_applied();
            }
            self.control(small(if ok { COPY_WRITTEN } else { COPY_SKIPPED }, seq));
        }
    }
    pub fn request_key(&self) {
        if !self.host && self.active.load(Relaxed) {
            self.control(small(RESYNC, 0));
        }
    }
    pub fn feature(&self, flag: u32) -> bool {
        self.active.load(Relaxed) && self.flags.load(Relaxed) & flag != 0
    }
    pub fn sharp(&self) -> bool {
        self.active.load(Relaxed) && self.host && self.flags.load(Relaxed) & SHARP != 0
    }
    fn native_detail(&self) -> bool {
        match self.rate.transport.load(Relaxed) {
            1 => true,
            2 => self.still.compact() && self.flags.load(Relaxed) & SHARP != 0,
            _ => false,
        }
    }
    pub fn rgb_first(&self, w: u32, h: u32, stride: usize, src: &[u8]) -> bool {
        if !self.sharp()
            || !self.still.compact()
            || !self.native_detail()
            || !self.wait_key.load(Relaxed)
            || self.rate.sent.load(Relaxed) != 0
            || self.displays.switching.load(Relaxed)
        {
            return false;
        }
        let budget = self.rate.target.load(Relaxed) as usize
            * 125
            * if self.still.rgb.indexed() { 3 } else { 1 };
        let Some(packet) = self.still.rgb.first(w, h, stride, src, budget) else {
            return false;
        };
        if self.video(&packet, w, h, crate::desktop::RGB_FIRST, true) {
            return true;
        }
        self.still.rgb.reset();
        false
    }
    pub fn rgb(
        &self,
        w: u32,
        h: u32,
        stride: usize,
        src: &[u8],
        can_publish: impl FnOnce() -> bool,
    ) -> bool {
        if !self.sharp()
            || !self.modern.load(Relaxed)
            || !self.native_detail()
            || self.wait_key.load(Relaxed)
        {
            return false;
        }
        let kbps = self.rate.target.load(Relaxed);
        let compact = self.still.compact() && w.max(h) >= 2560;
        let budget = if compact {
            let available = self
                .rate
                .patches
                .lock()
                .unwrap()
                .available(kbps, Instant::now());
            // A large repair may use every token. Keep room for one small
            // follow-up instead of immediately falling back to a much larger
            // video key. v7 also charges all outstanding bytes in wants().
            if self.still.rgb.indexed() {
                available.max(24 * 1024)
            } else {
                available
            }
        } else {
            (kbps as usize * 125 / self.stream_fps.load(Relaxed).max(1) as usize)
                .clamp(4096, 128 * 1024)
        };
        self.still
            .rgb
            .prepare_ordered(
                (w, h),
                stride,
                src,
                budget,
                |base, previous| {
                    // The independent QUIC stream can overtake the ordered
                    // video stream. Never reference an unconsumed scroll.
                    let updated = self.rate.reference_seq.load(Relaxed);
                    let acked = self.rate.acked.load(Relaxed);
                    self.still.offer(
                        base,
                        previous.filter(|_| acked.wrapping_sub(updated) < 1 << 31),
                    )
                },
                can_publish,
            )
            .is_some_and(|packet| {
                let sent = self.video(&packet, w, h, crate::desktop::RGB, false);
                if !sent {
                    self.still.rgb.reset();
                } else if compact {
                    self.rate.patches.lock().unwrap().charge(packet.len());
                }
                sent
            })
    }
    pub fn wants(&self) -> u32 {
        if !self.active.load(Relaxed) || !self.host || self.displays.switching.load(Relaxed) {
            return 0;
        }
        let ack = self.rate.acked.load(Relaxed);
        let sent = self.rate.sent.load(Relaxed);
        let pending = sent.wrapping_sub(ack);
        // A slow first decoder should not enlarge the queue or cause the
        // bitrate controller to treat device startup as network congestion.
        if ack == 0 && pending >= 2 {
            return 0;
        }
        // A large repaint or keyframe can occupy the link for many frame periods.
        // Sample the latest desktop after it drains instead of filling the
        // credit window with already outdated positions of the same scroll.
        if pending != 0 && sent.wrapping_sub(self.rate.repaint_seq.load(Relaxed)) < pending {
            return 0;
        }
        // A native UHD VideoToolbox session can still have a second
        // completion pending after one picture becomes ready. On a blocked
        // TCP socket preserve its place and the ordered display directory.
        // At a screen boundary the old encoder has been drained and the
        // directory can itself occupy that slot. Admit exactly one first
        // picture, then restore the reserve before the next submission.
        let reserve = if self.config.platform == 1
            && self.config.max_edge >= 2560
            && self.rate.transport.load(Relaxed) == 2
            && !(self.awaiting_display()
                && self.wait_key.load(Relaxed)
                && self.key_needed.load(Relaxed))
        {
            2
        } else {
            1
        };
        let window = self.rate.limit.load(Relaxed);
        if pending >= window
            || self.video.capacity() <= reserve
            || (pending >= 2
                && self.still.rgb.indexed()
                && self.rate.transfers.stalled(
                    sent,
                    pending,
                    self.rate.target.load(Relaxed),
                    window,
                    self.stream_fps.load(Relaxed),
                ))
        {
            let bucket = ((self.epoch.elapsed().as_millis() / 10) as u32).wrapping_add(1);
            if self.rate.blocked_slot.swap(bucket, Relaxed) != bucket {
                self.rate.blocked.fetch_add(1, Relaxed);
            }
            return 0;
        }
        if self.key_needed.swap(false, Relaxed) {
            2
        } else {
            1
        }
    }
    // Exactly one native encoder submits ordered access units. Never silently
    // discard a reference picture and then send dependent pictures.
    pub fn video(&self, data: &[u8], width: u32, height: u32, codec: u32, key: bool) -> bool {
        if !self.host || !self.active.load(Relaxed) || self.displays.switching.load(Relaxed) {
            return false;
        }
        let fail = || {
            self.wait_key.store(true, Relaxed);
            self.key_needed.store(true, Relaxed);
            self.rate.drops.fetch_add(1, Relaxed);
            false
        };
        if data.is_empty()
            || data.len() > MAX_VIDEO
            || self.video.capacity() <= 1
            || (!key && self.wait_key.load(Relaxed))
        {
            return fail();
        }
        let Ok(permit) = self.video.try_reserve() else {
            return fail();
        };
        self.wait_key.store(false, Relaxed);
        let seq = self.rate.sent.fetch_add(1, Relaxed).wrapping_add(1);
        if self.still.rgb.indexed() {
            if (key && data.len() > PROGRESS_MIN)
                || (codec == crate::desktop::RGB && data.len() > 96 * 1024)
            {
                self.rate.repaint_seq.store(seq, Relaxed);
            }
            self.rate.transfers.start(seq, data.len() as u32);
            if codec == crate::desktop::RGB_FIRST
                || (codec == crate::desktop::RGB && data.get(4).is_some_and(|b| b & 0x80 != 0))
            {
                self.rate.reference_seq.store(seq, Relaxed);
            }
        }
        self.still.advance(seq);
        permit.send(Frame::encode(data, width, height, codec, key, seq));
        true
    }
    pub async fn run(
        &self,
        peer: String,
        port: u16,
        pin: String,
        channels: Channels,
    ) -> Result<()> {
        self.run_with_web_port(peer, port, pin, channels, HTTPS_PORT)
            .await
    }
    async fn run_with_web_port(
        &self,
        peer: String,
        port: u16,
        pin: String,
        channels: Channels,
        web_port: u16,
    ) -> Result<()> {
        let pin = zeroize::Zeroizing::new(pin);
        let (tx, mut offers) = mpsc::channel(1);
        let web = self.host && self.config.flags & TCP_ONLY == 0;
        let stream = async {
            let start = async {
                if self.host {
                    self.host_pair(&peer, port, &pin).await
                } else {
                    self.client_pair(net::parse(&peer)?, port, &pin).await
                }
            };
            let (wire, settings) = tokio::select! {
                biased;
                _=self.cancel.notified()=>return Ok(()),
                r=start=>r?,
                session=Box::pin(self.wait_browser(&mut offers)), if web=>{
                    drop(pin);
                    return self.serve_browser(session, channels).await;
                }
            };
            drop(pin);
            self.supervise(wire, channels, settings, &peer, port).await
        };
        if !self.host {
            return stream.await;
        }
        // Keep HTTPS responsive even during approval, ICE and reconnects.
        // Dropping this future closes the listener and aborts its workers.
        tokio::pin!(stream);
        tokio::select! {
            biased;
            result=&mut stream=>result,
            result=self.serve_gateways(&peer, web_port, tx)=>result,
        }
    }
    async fn host_pair(&self, peer: &str, port: u16, pin: &str) -> Result<(Wire, Config)> {
        self.host_pair_for(peer, port, pin, Duration::from_secs(300))
            .await
    }
    // Network preferences apply only to outgoing control. A desktop host
    // always accepts both transports and keeps its independent web gateway.
    pub fn use_desktop_routes(&mut self) {
        self.preferred = true;
        if self.host {
            self.config.flags &= !(TCP_ONLY | UDP_ONLY);
        }
    }
    fn network_mode(&self) -> net::Mode {
        if !self.preferred || self.config.flags & TCP_ONLY != 0 {
            net::Mode::Fixed
        } else if self.config.flags & UDP_ONLY != 0 || self.peer_udp_only.load(Relaxed) {
            net::Mode::UdpOnly
        } else {
            net::Mode::Auto
        }
    }
    async fn host_pair_for(
        &self,
        peer: &str,
        port: u16,
        initial_pin: &str,
        lifetime: Duration,
    ) -> Result<(Wire, Config)> {
        let mut pin = zeroize::Zeroizing::new(initial_pin.to_owned());
        let mut expires = tokio::time::Instant::now() + lifetime;
        let target = if peer.trim().is_empty() {
            None
        } else {
            Some(net::parse(peer)?)
        };
        let listeners = net::Listeners::open(
            port,
            target,
            self.config.flags & TCP_ONLY != 0,
            None,
            self.bind_ip,
            self.network_mode(),
        )?;
        *self.admission.write().await = true;
        self.report(READY, listeners.description(), self.config);
        let mut failures = 0;
        loop {
            // An explicit share stays up until the owner stops it. Rotate
            // the short-lived code in place even on a manual-only share.
            let (mut w, _attempt) = {
                let accepting = listeners.accept_guarded(&self.admission);
                tokio::pin!(accepting);
                loop {
                    tokio::select! {
                        biased;
                        _=tokio::time::sleep_until(expires)=>{
                            let mut next=crate::auth::pin();
                            ensure!(next!=0,"无法生成配对码");
                            if next.to_string()==pin.as_str(){
                                next=crate::auth::pin();
                                ensure!(next!=0&&next.to_string()!=pin.as_str(),"无法更新配对码");
                            }
                            pin=zeroize::Zeroizing::new(next.to_string());
                            self.report(NEW_PIN,pin.as_str(),self.config);
                            expires=tokio::time::Instant::now()+lifetime;
                        },
                        result=&mut accepting=>break result?,
                    }
                }
            };
            let policy = self.access().native();
            let Ok(Ok(auth)) = timeout(
                Duration::from_secs(8),
                policy.authenticate_host(&mut w, &pin),
            )
            .await
            else {
                failures += 1;
                if failures == 5 {
                    // A queued rebind must never turn a lockout into a
                    // fresh share, even before the UI sees the event.
                    self.web_slot.close();
                    self.report(LOCKOUT, "验证失败次数过多，已暂停访问", self.config);
                    bail!("配对失败次数过多，请重新共享");
                }
                self.report(
                    INFO,
                    format!("验证失败 {failures}/5 · 等待重新连接"),
                    self.config,
                );
                continue;
            };
            let mut buf = [0; 8];
            timeout(Duration::from_secs(5), w.rx.read_exact(&mut buf)).await??;
            let settings =
                Config::decode_from(buf, w.session_secret.is_some())?.negotiate(self.config);
            if !auth.still_allowed(&policy, &self.access().native()) {
                self.report(INFO, "访问授权已变更 · 等待重新验证", self.config);
                continue;
            }
            w.stop_listening();
            self.web_slot.close();
            drop(listeners);
            if auth.manual {
                let mut prompt = settings;
                if auth.enroll {
                    prompt.flags |= CAN_TRUST;
                }
                self.report(APPROVE, w.peer.ip().to_string(), prompt);
                // The client cannot send another frame until our approval
                // reply. A cancel-safe read detects TCP EOF or QUIC close
                // without leaving a reader behind to swallow later input.
                let mut unexpected = [0u8; 1];
                tokio::select! {
                    biased;
                    _=self.access().revoked(&auth,&policy)=>bail!("访问授权已变更，请重新连接"),
                    _=self.approved.notified()=>{},
                    _=w.rx.read(&mut unexpected)=>bail!("对端已取消连接"),
                    _=tokio::time::sleep(Duration::from_secs(45))=>bail!("未确认连接，已取消"),
                }
                ensure!(
                    auth.still_allowed(&policy, &self.access().native()),
                    "访问授权已变更，请重新连接"
                );
            }
            let enrollment = if auth.enroll
                && (policy.vault.personal() || (auth.manual && self.grant.load(Relaxed)))
            {
                Some(Device::new(w.peer, settings.platform)?)
            } else {
                None
            };
            let reply = Config {
                platform: self.config.platform,
                ..settings
            };
            send(&mut w.tx, &reply.encode_to(w.session_secret.is_some())).await?;
            send(&mut w.tx, &[u8::from(enrollment.is_some())]).await?;
            if let Some(d) = enrollment {
                d.issue(&mut w).await?;
                let mut grant = self.enrolled.lock().unwrap();
                if auth.still_allowed(&policy, &self.access().native()) {
                    *grant = Some(d);
                    self.report(ENROLLED, "已授权信任设备", self.config);
                } else {
                    self.report(INFO, "授权设置已变更 · 未保存信任设备", self.config);
                }
            }
            return Ok((w, settings));
        }
    }
    async fn client_pair(
        &self,
        target: SocketAddr,
        port: u16,
        pin: &str,
    ) -> Result<(Wire, Config)> {
        if self.policy.login == TRUSTED {
            ensure!(
                self.policy.known(target),
                "此地址尚未受信任，请先用配对码或固定密码请求信任"
            );
        }
        let mut udp = None;
        if self.config.flags & TCP_ONLY == 0 {
            self.report(INFO, "正在建立 UDP 直连…", self.config);
            if let Ok(Ok(w)) = timeout(
                Duration::from_millis(2400),
                net::dial_udp(target, port, self.preferred),
            )
            .await
            {
                udp = Some(w)
            } else if self.network_mode() == net::Mode::UdpOnly {
                bail!("仅 UDP 直连未能建立，请检查防火墙或切回自动模式。");
            }
        }
        let mut w = if let Some(w) = udp {
            w
        } else {
            self.report(INFO, "正在尝试 TCP 直连…", self.config);
            timeout(
                Duration::from_secs(7),
                net::dial_tls(target, port, self.network_mode() == net::Mode::Auto),
            )
            .await
            .context("无法直连，请检查对方共享状态、IP 和防火墙")??
        };
        timeout(
            Duration::from_secs(9),
            self.policy.authenticate_client(&mut w, target, pin),
        )
        .await
        .context("配对超时")?
        .map_err(|_| anyhow!("验证失败，请核对登录方式、密码或信任状态"))?;
        send(
            &mut w.tx,
            &self.config.encode_to(w.session_secret.is_some()),
        )
        .await?;
        self.report(INFO, "验证通过 · 正在建立会话…", self.config);
        let mut buf = [0; 8];
        timeout(Duration::from_secs(50), w.rx.read_exact(&mut buf))
            .await
            .context("对方未确认连接")?
            .context("对方已取消共享")?;
        let settings = Config::decode_from(buf, w.session_secret.is_some())?.negotiate(self.config);
        let status = timeout(Duration::from_secs(5), w.rx.read_u8()).await??;
        ensure!(
            status == 0 || (status == 1 && self.policy.login & REQUEST != 0),
            "信任授权状态错误"
        );
        if status == 1 {
            let d = timeout(
                Duration::from_secs(5),
                Device::receive(&mut w, target, settings.platform),
            )
            .await??;
            *self.enrolled.lock().unwrap() = Some(d);
            self.report(ENROLLED, "对方已信任本机", self.config);
        }
        Ok((w, settings))
    }
    // A queue insertion is not a decoder completion. Only release a credit
    // after the consumer has finished with the access unit. Keep the socket
    // reader available for audio and control. Frame drops must not overtake
    // outstanding pictures on the ordered ACK stream.
    fn reserve_credit(&self, seq: u32) -> Result<()> {
        let mut credits = self.credits.lock().unwrap();
        ensure!(credits.len() < 64, "视频发送窗口越界");
        credits.push_back((seq, false));
        Ok(())
    }
    fn complete_credit(&self, discarded: bool) {
        let mut credits = self.credits.lock().unwrap();
        let item = if discarded {
            // Only the single network reader can append or discard.
            credits.back_mut()
        } else {
            // Native consumers release in the order in which they dequeue.
            credits.front_mut()
        };
        if let Some(entry) = item {
            entry.1 = true;
        }
        while let Some(&(seq, true)) = credits.front() {
            credits.pop_front();
            if seq != 0 {
                self.control(small(ACK, seq));
            }
        }
    }
    pub fn video_consumed(&self) {
        self.complete_credit(false);
    }
    // Absorb short decoder startup stalls. Never let decoding stop input delivery
    // or grow an unbounded video queue. Timeouts trigger keyframe recovery.
    async fn queue_video(&self, seq: u32, frame: Frame) -> Result<bool> {
        struct Pending<'a>(&'a Session, bool);
        impl Drop for Pending<'_> {
            fn drop(&mut self) {
                if !self.1 {
                    self.0.complete_credit(true);
                }
            }
        }
        // select! can drop the reader while the decoder queue is full.
        // An abandoned reservation has no native lease to release it later.
        self.reserve_credit(seq)?;
        let mut lease = Pending(self, false);
        lease.1 = self.offer_frame(frame).await;
        Ok(lease.1)
    }
    async fn offer_frame(&self, frame: Frame) -> bool {
        let mut item = match self.display_key().filter(|_| frame.key) {
            Some(revision) => Media::DisplayKey(revision, frame),
            None => Media::Video(frame),
        };
        // IDR upload / software colour conversion can briefly exceed two
        // refresh periods. Credit withholding already stops new work.
        let deadline = tokio::time::Instant::now() + Duration::from_millis(85);
        loop {
            match self.media_tx.try_send(item) {
                Ok(()) => return true,
                Err(sync::TrySendError::Disconnected(_)) => return false,
                Err(sync::TrySendError::Full(f)) => item = f,
            }
            if tokio::time::timeout_at(deadline, self.space.notified())
                .await
                .is_err()
            {
                return false;
            }
        }
    }
    async fn deliver_input(&self, input: Input) -> Result<()> {
        let revision = self.display_revision();
        if self.displays.blocked.load(Relaxed) {
            return Ok(());
        }
        let mut message = if revision == 0 {
            Media::Input(input)
        } else {
            Media::DisplayInput(revision, input)
        };
        let deadline = tokio::time::Instant::now() + Duration::from_millis(350);
        loop {
            match self.media_tx.try_send(message) {
                Ok(()) => break,
                Err(sync::TrySendError::Full(item)) => message = item,
                Err(sync::TrySendError::Disconnected(_)) => bail!("输入已停止"),
            }
            tokio::time::timeout_at(deadline, self.space.notified())
                .await
                .context("输入队列等待超时")?;
        }
        Ok(())
    }
    async fn read_loop(
        &self,
        reader: &mut net::Reader,
        config: Config,
        start: Instant,
    ) -> Result<()> {
        let mut clipboard = Assembly::default();
        let mut detail = crate::still::Assembly::default();
        let mut need_key = true;
        let mut last_resync = None;
        let mut incoming_seq = 0u32;
        let mut opening = flow::Opening::default();
        loop {
            let report = !self.host && self.still.rgb.indexed();
            let expected = incoming_seq.wrapping_add(1);
            let packet = async {
                if report {
                    read_progress(reader, false, expected, |received, total| {
                        self.rate.frame_progress(expected, received, total);
                        self.heard();
                        let _ = self.ctrl.try_send(frame_progress(expected, received));
                    })
                    .await
                } else {
                    read(reader, self.host).await
                }
            };
            let (tag, mut b) = self
                .rate
                .packet_timeout(Duration::from_secs(9), report, packet)
                .await
                .context("网络超时")?
                .context("对方已断开")?;
            match tag {
                VIDEO => {
                    let (seq, mut f) = Frame::decode(b, config.max_edge)?;
                    if seq == 1 {
                        self.rate.first_percent.store(0, Relaxed);
                    }
                    incoming_seq = incoming_seq.wrapping_add(1);
                    ensure!(seq == incoming_seq, "视频序列错误");
                    self.still.advance(seq);
                    self.rate.count(f.data.len(), start.elapsed(), f.codec);
                    if matches!(f.codec, crate::desktop::RGB | crate::desktop::RGB_FIRST) {
                        ensure!(
                            self.modern.load(Relaxed)
                                && config.flags & SHARP != 0
                                && self.native_detail(),
                            "未协商原色增量"
                        );
                        if f.codec == crate::desktop::RGB_FIRST {
                            f.data = self.still.rgb.decode_key(
                                f.width,
                                f.height,
                                f.data,
                                &mut f.upload,
                            )?;
                            f.codec = crate::desktop::RGB;
                        } else if !need_key {
                            if let Some(data) = self.still.rgb.decode_update(
                                f.width,
                                f.height,
                                f.data.clone(),
                                &mut f.upload,
                            )? {
                                f.data = data;
                            } else {
                                need_key = true;
                            }
                        }
                    } else {
                        self.still.rgb.cancel_prediction();
                    }
                    if !need_key || f.key {
                        need_key = !self.queue_video(seq, f).await?;
                    } else {
                        self.reserve_credit(seq)?;
                        self.complete_credit(true);
                    }
                    if need_key {
                        self.still.rgb.cancel_prediction();
                        self.rate.drops.fetch_add(1, Relaxed);
                        if last_resync
                            .is_none_or(|t: Instant| t.elapsed() > Duration::from_millis(100))
                        {
                            self.request_key();
                            last_resync = Some(Instant::now());
                        }
                    }
                    // Credits already limit decoder startup. Keep reading
                    // heartbeats and Stop while the first picture is held.
                }
                ACK => {
                    let seq = b.get_u32();
                    ensure!(
                        self.rate.acked.load(Relaxed).wrapping_add(1) == seq
                            && self.rate.acked.load(Relaxed) != self.rate.sent.load(Relaxed),
                        "视频序列错误"
                    );
                    if seq == 1 {
                        opening.finish(&self.rate, config);
                    }
                    self.rate.acked.store(seq, Relaxed);
                    if seq == 1 {
                        self.rate.first_percent.store(0, Relaxed);
                    }
                }
                FRAME_PROGRESS => {
                    ensure!(self.still.rgb.indexed(), "未协商画面传输进度");
                    let seq = b.get_u32();
                    let received = b.get_u32();
                    let size = self.rate.transfers.note(
                        seq,
                        received,
                        self.rate.sent.load(Relaxed),
                        self.rate.acked.load(Relaxed),
                    )?;
                    if seq == 1 {
                        opening.progress(received, Instant::now());
                    }
                    self.rate.frame_progress(seq, received, size);
                    self.heard();
                }
                DISPLAY_LIST => {
                    if self.incoming_displays(b)? {
                        need_key = true;
                        last_resync = None;
                    }
                }
                DISPLAY_SELECT => {
                    ensure!(self.supports_displays(), "未协商屏幕选择");
                    self.request_display(b.get_u32(), b.get_u32());
                }
                DISPLAY_ACK => {
                    ensure!(self.supports_displays(), "未协商屏幕切换");
                    self.confirm_display(b.get_u32());
                }
                PRESENTATION => {
                    ensure!(self.modern.load(Relaxed) && self.host, "未协商播放统计");
                    self.screen_meter.apply(b)?;
                }
                DETAIL => {
                    ensure!(
                        !self.host
                            && self.rate.transport.load(Relaxed) == 2
                            && self.still.supports_tcp(config)
                            && config.flags & SHARP != 0,
                        "未协商原色图块"
                    );
                    if let Some(picture) = detail.accept(b, config.max_edge)? {
                        self.still
                            .receive(
                                picture,
                                &self.media_tx,
                                &self.rate.bytes,
                                &Some(|id| self.control(small(RGB_READY, id))),
                            )
                            .await?;
                    }
                }
                RGB_READY => {
                    ensure!(
                        self.modern.load(Relaxed) && config.flags & SHARP != 0,
                        "未协商原色增量"
                    );
                    self.still.rgb.confirm(b.get_u32());
                }
                FILE_PACKET => {
                    ensure!(
                        self.feature(FILES) && self.rate.transport.load(Relaxed) == 2,
                        "未授权文件传输"
                    );
                    self.files.receive(b)?;
                }
                RESYNC => {
                    self.still.rgb.reset();
                    self.key_needed.store(true, Relaxed);
                }
                COPY => {
                    ensure!(
                        config.flags & CLIP != 0
                            && config.flags & VIEW_ONLY == 0
                            && self.rate.transport.load(Relaxed) == 2,
                        "未授权剪贴板"
                    );
                    clipboard.accept(b, &self.clipboard)?;
                    self.control(small(COPY_ACK, self.clipboard.confirmed_packet()));
                }
                COPY_WRITTEN | COPY_SKIPPED => {
                    ensure!(config.flags & CLIP != 0, "未授权剪贴板回执");
                    if self.clipboard.completed(b.get_u32(), tag == COPY_WRITTEN) {
                        self.send_paste();
                    }
                }
                COPY_ACK => {
                    ensure!(config.flags & CLIP != 0, "未授权剪贴板确认");
                    self.clipboard.acknowledge(b.get_u32())?;
                }
                SOUND => {
                    ensure!(
                        config.flags & AUDIO != 0 && self.rate.transport.load(Relaxed) == 2,
                        "未授权音频"
                    );
                    self.audio.push(b);
                }
                INPUT => {
                    ensure!(config.flags & VIEW_ONLY == 0, "仅查看模式");
                    let (seq, input) = Input::decode(b)?;
                    let modern = self.modern.load(Relaxed);
                    ensure!(input.kind != IME || modern, "未协商输入法切换");
                    if modern {
                        ensure!(
                            seq == self.accepted.load(Relaxed).wrapping_add(1),
                            "输入顺序错误"
                        );
                    }
                    // Adjacent moves coalesce on the sender. A move here
                    // may be the final position before a button press.
                    self.deliver_input(input).await?;
                    if modern {
                        self.accepted.store(seq, Relaxed);
                        self.receipt.notify_one();
                    }
                }
                INPUT_ACK if self.modern.load(Relaxed) => self.keys.ack(b.get_u32())?,
                GOODBYE if self.modern.load(Relaxed) => return Ok(()),
                INPUT_ACK | GOODBYE => bail!("未协商的控制消息"),
                PING => self.control(small(PONG, b.get_u32())),
                PONG => {
                    self.heard();
                    let now = start.elapsed().as_millis() as u32;
                    let stamp = b.get_u32();
                    if self.host && self.rate.transport.load(Relaxed) == 2 {
                        self.rate.tcp.pong(stamp, now);
                    }
                    let rtt = now.wrapping_sub(stamp);
                    self.rate.rtt.store(rtt.clamp(1, 9999), Relaxed);
                }
                _ => unreachable!(),
            }
        }
    }
    // The viewer initiated the main stream. The host opens the one
    // bidirectional stream available in the other direction for clipboard
    // transfers. It has lower priority than interactive traffic.
    async fn clipboard_stream(&self, conn: Option<&quinn::Connection>) -> Result<()> {
        let Some(conn) = conn.filter(|_| self.feature(CLIP)) else {
            return std::future::pending().await;
        };
        let (mut tx, mut rx) = if self.host {
            let (mut tx, rx) = conn.open_bi().await?;
            tx.write_all(b"LDC2").await?;
            (tx, rx)
        } else {
            let (tx, mut rx) = conn.accept_bi().await?;
            let mut tag = [0; 4];
            rx.read_exact(&mut tag).await?;
            ensure!(&tag == b"LDC2", "剪贴板通道格式错误");
            (tx, rx)
        };
        let _ = tx.set_priority(-5);
        let sending = async {
            loop {
                let data = tokio::select! {
                    biased;
                    b=self.clipboard.next(8)=>b,
                    b=self.files.next(self.rate.target.load(Relaxed),self.rate.rtt.load(Relaxed)),if self.feature(FILES)=>b,
                };
                tx.write_all(&data).await?;
            }
        };
        let receiving = async {
            let mut assembly = Assembly::default();
            loop {
                let mut head = [0; PREFIX];
                rx.read_exact(&mut head).await?;
                let len = u32::from_be_bytes(head[1..].try_into().unwrap()) as usize;
                ensure!(
                    (head[0] == COPY && (10..=crate::exchange::CHUNK + 9).contains(&len))
                        || (head[0] == FILE_PACKET
                            && self.feature(FILES)
                            && (5..=crate::files::MAX_WIRE).contains(&len)),
                    "无效的剪贴板包"
                );
                let mut data = vec![0; len];
                rx.read_exact(&mut data).await?;
                if head[0] == FILE_PACKET {
                    self.files.receive(data.into())?;
                    continue;
                }
                assembly.accept(data.into(), &self.clipboard)?;
                self.control(small(COPY_ACK, self.clipboard.confirmed_packet()));
            }
        };
        tokio::select! {r=sending=>r,r=receiving=>r}
    }
    async fn write_loop(
        &self,
        writer: &mut net::Writer,
        ch: &mut Channels,
        start: Instant,
        pending: &mut Bytes,
    ) -> Result<()> {
        let audio_tcp = self.host && self.feature(AUDIO) && self.rate.transport.load(Relaxed) == 2;
        let clip = self.feature(CLIP) && self.rate.transport.load(Relaxed) == 2;
        let tcp_detail =
            self.host && self.rate.transport.load(Relaxed) == 2 && self.native_detail();
        let measure = self.host
            && self.rate.transport.load(Relaxed) == 2
            && self.config.max_edge >= 2560
            && self.modern.load(Relaxed);
        let mut written = 0u64;
        let mut ping = interval(Duration::from_millis(500));
        ping.set_missed_tick_behavior(MissedTickBehavior::Skip);
        loop {
            let (b, video) = tokio::select! {
                biased;
                _=ping.tick()=>{
                    let stamp=start.elapsed().as_millis() as u32;
                    if measure {self.rate.tcp.ping(stamp,written);}
                    (small(PING,stamp),false)
                },
                Some(b)=ch.ctrl.recv()=>(b,false),
                _=self.receipt.notified(),if self.host && self.modern.load(Relaxed)=>(small(INPUT_ACK,self.accepted.load(Relaxed)),false),
                b=self.keys.next(self.modern.load(Relaxed)),if !self.host=>(b,false),
                b=self.audio.stream(),if audio_tcp=>(b,false),
                Some(b)=ch.video.recv()=>{
                    self.flush_directory();
                    let count=b[0]==VIDEO;
                    (b,count)
                },
                b=self.still.next_chunk(),if tcp_detail=>(b,false),
                b=self.clipboard.next(4),if clip=>(b,false),
                b=self.files.next(self.rate.target.load(Relaxed),self.rate.rtt.load(Relaxed)),if clip&&self.feature(FILES)=>(b,false),
            };
            // write_all_buf advances the caller-owned slice on each write,
            // so a concurrent Stop can finish precisely the unsent suffix.
            let len = b.len();
            let codec = if video {
                b[PREFIX + META - 2] as u32
            } else {
                0
            };
            *pending = b;
            let may_report =
                video && self.still.rgb.indexed() && len > PREFIX + META + PROGRESS_MIN;
            self.rate
                .packet_timeout(Duration::from_secs(6), may_report, async {
                    writer.write_all_buf(pending).await?;
                    writer.flush().await
                })
                .await
                .context("发送超时")??;
            written = written.saturating_add(len as u64);
            if video {
                self.rate.count(len - META - PREFIX, start.elapsed(), codec)
            }
        }
    }
    async fn meter(&self, settings: Config, quic: Option<&quinn::Connection>) -> Result<()> {
        let mut last = Instant::now();
        let mut min_rtt = 180;
        let mut last_switches = 0;
        let mut decoder = DecoderWatch::default();
        let mut control = flow::Controller::default();
        loop {
            tokio::time::sleep(Duration::from_secs(1)).await;
            if self.modern.load(Relaxed) && self.silent_for() > 3200 {
                return Err(resume::Interrupted.into());
            }
            let mut viewer = Stats::default();
            self.routes.add_to(&mut viewer);
            let ms = last.elapsed().as_millis() as u32;
            self.rate.path_rtt.store(
                quic.map_or(0, |q| q.rtt().as_millis().clamp(1, u32::MAX as u128) as u32),
                Relaxed,
            );
            if self.host && self.modern.load(Relaxed) && settings.max_edge >= 2560 {
                self.screen_meter.add_to(&mut viewer);
                control.update(&self.rate, settings, viewer, quic, ms);
            } else {
                if last_switches != viewer.switches {
                    last_switches = viewer.switches;
                    self.rate.pressure.store(0, Relaxed);
                    self.rate.avg_rtt.store(0, Relaxed);
                    min_rtt = 180;
                }
                if let Some(q) = quic {
                    min_rtt = min_rtt.min(if viewer.route_rtt_us > 0 {
                        viewer.route_rtt_us.div_ceil(1000)
                    } else {
                        q.rtt().as_millis().clamp(1, 180) as u32
                    });
                }
                self.rate.update(settings, ms, &mut min_rtt);
            }
            if !self.host {
                decoder.tick(self, Instant::now())?;
                let sample = self.screen_meter.publish(ms);
                if self.modern.load(Relaxed) {
                    // Optional telemetry must never stall input or end a session.
                    let _ = self.ctrl.try_send(sample);
                }
            }
            last = Instant::now();
        }
    }
}

#[cfg(test)]
mod tests {
    mod conditions;
    mod dual;
    mod extended;
    mod keyboard;
    mod refresh;
    mod reliability;
    mod routes;
    use super::*;
    use std::net::UdpSocket;
    use tokio::time::sleep;
    async fn event(s: &Session, kind: u32) -> Event {
        loop {
            while let Ok(e) = s.events.lock().unwrap().try_recv() {
                assert_ne!(e.kind, END, "{}", e.text);
                if e.kind == kind {
                    return e;
                }
            }
            sleep(Duration::from_millis(10)).await;
        }
    }
    // Choosing an ephemeral UDP socket alone can pick a TCP port owned
    // by another test or still in TIME_WAIT after a reconnect.
    fn reserve_loopback() -> UdpSocket {
        for _ in 0..64 {
            let tcp = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
            if let Ok(udp) = UdpSocket::bind(tcp.local_addr().unwrap()) {
                return udp;
            }
        }
        panic!("no loopback port available for both TCP and UDP")
    }
    fn port() -> u16 {
        reserve_loopback().local_addr().unwrap().port()
    }
    #[tokio::test]
    async fn https_survives_native_approval_and_stream_until_stop() {
        use crate::browser::{http::tests::Browser, links::Links};
        use tokio::net::TcpStream;

        timeout(Duration::from_secs(10), async {
            let config = Config {
                platform: 1,
                max_edge: 1920,
                fps: 60,
                mbps: 18,
                flags: 0,
                codec: 1,
            };
            let (web, token) = Links::loopback_reader();
            let (mut host, channels) = Session::new(true, config);
            let h = Arc::get_mut(&mut host).unwrap();
            h.bind_ip = Some(std::net::Ipv4Addr::LOCALHOST.into());
            h.policy.vault.web = web;
            let service = reserve_loopback();
            let browser = Browser::new(service.local_addr().unwrap(), &h.policy.vault.web, token);
            let https = browser.addr.port();
            let (viewer, vc) = Session::new(
                false,
                Config {
                    platform: 2,
                    flags: TCP_ONLY,
                    ..config
                },
            );
            // The host binds only to loopback. A zero client port skips
            // reverse listening and connects only to that temporary port.
            let p = port();
            let state = host.clone();
            let host_task = tokio::spawn(async move {
                state
                    .run_with_web_port(String::new(), p, "12945678".into(), channels, https)
                    .await
            });
            event(&host, READY).await;
            browser.assert_status(false).await;
            let idle = TcpStream::connect(browser.addr).await.unwrap();
            let client = viewer.clone();
            let viewer_task = tokio::spawn(async move {
                client
                    .run(format!("127.0.0.1:{p}"), 0, "12945678".into(), vc)
                    .await
            });
            event(&host, APPROVE).await;
            assert!(!host.active.load(Relaxed));
            browser.assert_status(true).await;
            host.approved.notify_one();
            event(&host, LIVE).await;
            event(&viewer, LIVE).await;
            let media = async {
                let sample = Input {
                    kind: MOVE,
                    x: 1342,
                    y: 765,
                };
                viewer.input(sample);
                loop {
                    if let Ok(Media::Input(input)) = host.media.lock().unwrap().try_recv() {
                        assert_eq!(input, sample);
                        break;
                    }
                    sleep(Duration::from_millis(5)).await;
                }
            };
            tokio::join!(browser.assert_page(), browser.assert_status(true), media);
            assert!(host.active.load(Relaxed));
            // Stopping has to cancel an incomplete handshake immediately.
            host.cancel.notify_one();
            timeout(Duration::from_secs(1), host_task)
                .await
                .unwrap()
                .unwrap()
                .unwrap();
            assert!(TcpStream::connect(browser.addr).await.is_err());
            drop(idle);
            viewer.cancel.notify_one();
            viewer_task.await.unwrap().unwrap();
        })
        .await
        .unwrap();
    }

    async fn scenario(flags: u32, client_flags: u32, punch: bool, ip: &str) {
        let config = Config {
            platform: 2,
            max_edge: 1920,
            fps: 60,
            mbps: 12,
            codec: 1,
            flags,
        };
        let (mut h, hc) = Session::new(true, config);
        let (v, vc) = Session::new(
            false,
            Config {
                platform: 1,
                flags: client_flags | MAP,
                ..config
            },
        );
        let p = port();
        let q = if punch { port() } else { 0 };
        let viewer = format!("{ip}:{q}");
        let host = format!("{ip}:{p}");
        Arc::get_mut(&mut h).unwrap().bind_ip = Some(host.parse::<SocketAddr>().unwrap().ip());
        let screen = h.clone();
        let viewer_state = v.clone();
        let host_worker = tokio::spawn(async move {
            let r = screen
                .run(
                    if punch { viewer } else { String::new() },
                    p,
                    "12945678".into(),
                    hc,
                )
                .await;
            screen.report(END, format!("{r:?}"), config)
        });
        event(&h, READY).await;
        let client_worker = tokio::spawn(async move {
            let r = viewer_state.run(host, q, "12945678".into(), vc).await;
            viewer_state.report(END, format!("{r:?}"), config);
        });
        event(&h, APPROVE).await;
        assert_eq!(h.wants(), 0);
        assert!(!v.active.load(Relaxed));
        h.approved.notify_one();
        event(&h, LIVE).await;
        let e = event(&v, LIVE).await;
        let tcp = (flags | client_flags) & TCP_ONLY != 0;
        assert_eq!(v.stats().transport, if tcp { 2 } else { 1 }, "{}", e.text);
        assert_eq!(h.wants(), 2);
        let mut bytes = vec![5; 200_000];
        bytes[..5].copy_from_slice(&[0, 0, 0, 1, 0x65]);
        assert!(h.video(&bytes, 1280, 720, 1, true));
        v.input(Input {
            kind: 5,
            x: 227,
            y: 1,
        });
        sleep(Duration::from_millis(80)).await;
        assert_eq!(
            h.rate.acked.load(Relaxed),
            0,
            "cold decoder must hold first credit"
        );
        v.video_consumed();
        while h.rate.acked.load(Relaxed) == 0 {
            sleep(Duration::from_millis(5)).await
        }
        let Media::Video(frame) = v.media.lock().unwrap().try_recv().unwrap() else {
            panic!()
        };
        assert_eq!(frame.data, bytes);
        if flags & VIEW_ONLY == 0 {
            let Media::Input(key) = h.media.lock().unwrap().try_recv().unwrap() else {
                panic!()
            };
            assert_eq!(
                key,
                Input {
                    kind: 5,
                    x: 224,
                    y: 1
                }
            );
        } else {
            assert!(h.media.lock().unwrap().try_recv().is_err())
        }
        host_worker.abort();
        client_worker.abort();
        let _ = tokio::join!(host_worker, client_worker);
    }
    #[tokio::test]
    async fn udp_real_io() {
        timeout(Duration::from_secs(6), scenario(0, 0, false, "127.0.0.1"))
            .await
            .unwrap()
    }
    #[tokio::test]
    async fn tcp_real_io() {
        timeout(
            Duration::from_secs(6),
            scenario(0, TCP_ONLY, false, "127.0.0.1"),
        )
        .await
        .unwrap()
    }
    #[tokio::test]
    async fn fallback_and_view_only() {
        timeout(
            Duration::from_secs(8),
            scenario(TCP_ONLY | VIEW_ONLY, 0, false, "127.0.0.1"),
        )
        .await
        .unwrap()
    }
    #[tokio::test]
    async fn ipv6_real_io() {
        timeout(Duration::from_secs(6), scenario(0, 0, false, "[::1]"))
            .await
            .unwrap()
    }
    #[tokio::test]
    async fn udp_punch_loopback() {
        timeout(Duration::from_secs(6), scenario(0, 0, true, "127.0.0.1"))
            .await
            .unwrap()
    }
    #[tokio::test]
    async fn tcp_punch_loopback() {
        timeout(
            Duration::from_secs(8),
            scenario(TCP_ONLY, TCP_ONLY, true, "127.0.0.1"),
        )
        .await
        .unwrap()
    }
}

#[cfg(test)]
mod recovery {
    use super::*;
    const CFG: Config = Config {
        platform: 1,
        max_edge: 1920,
        fps: 60,
        mbps: 20,
        codec: 1,
        flags: ADAPTIVE,
    };

    #[test]
    fn congested_tcp_keeps_room_for_both_videotoolbox_completions() {
        let (s, mut channels) = Session::new(
            true,
            Config {
                max_edge: 3840,
                ..CFG
            },
        );
        s.active.store(true, Relaxed);
        s.rate.limit.store(9, Relaxed);
        s.rate.transport.store(2, Relaxed);
        s.still.set_compact(true);
        let publish = |key| s.video(&[0, 0, 1, 5], 3840, 2160, 1, key);
        assert_eq!(s.wants(), 2);
        assert!(publish(true));
        channels.video.try_recv().unwrap();
        s.rate.acked.store(1, Relaxed);
        assert_eq!(s.wants(), 1);
        assert_eq!(s.wants(), 1);
        assert!(publish(false));
        // One completion remains outstanding. Do not admit a third
        // submission into a temporarily blocked two-picture queue.
        assert_eq!(s.wants(), 0);
        assert!(publish(false));
        assert_eq!(s.rate.drops.load(Relaxed), 0);
        channels.video.try_recv().unwrap();
        channels.video.try_recv().unwrap();
        assert_eq!(s.wants(), 1);
    }
    #[test]
    fn broken_reference_chain_needs_a_key() {
        let (s, mut channels) = Session::new(true, CFG);
        s.active.store(true, Relaxed);
        s.rate.limit.store(4, Relaxed);
        assert_eq!(s.wants(), 2);
        let supply = |key| s.video(&[0, 0, 1, 5], 1920, 1080, 1, key);
        assert!(supply(true));
        assert!(supply(false));
        assert_eq!(s.wants(), 0);
        assert!(!supply(false));
        channels.video.try_recv().unwrap();
        assert_eq!(s.wants(), 0, "first frame still held by decoder");
        s.rate.acked.store(1, Relaxed);
        assert_eq!(s.wants(), 2);
        assert!(!supply(false));
        assert!(supply(true));
        assert_eq!(s.stats().dropped, 2);
        assert_eq!(s.rate.sent.load(Relaxed), 3);
    }
    #[tokio::test]
    async fn catch_up_only_over_complete_rgb_frames_and_release_credits_in_order() {
        let (s, mut channels) = Session::new(false, CFG);
        s.active.store(true, Relaxed);
        s.flags.store(SHARP, Relaxed);
        let rgb = crate::desktop::RGB;
        let frame = |value: u8, codec, width| Frame {
            upload: Default::default(),
            width,
            height: 32,
            codec,
            key: codec == 1,
            data: Bytes::from(vec![value; width as usize * 32 * 4]),
        };
        for i in 1..=3 {
            assert!(s.queue_video(i, frame(i as u8, rgb, 3840)).await.unwrap());
        }
        let receive = |presentation| match s.receive_media(Duration::ZERO, presentation) {
            Some(Media::Video(f)) => f.data[0],
            _ => panic!("missing picture"),
        };
        // A three-frame burst must cost one upload, with or without F9.
        assert_eq!(receive(Some(false)), 3);
        for i in 1..=2 {
            assert_eq!(channels.ctrl.try_recv().unwrap(), small(ACK, i));
        }
        assert!(channels.ctrl.try_recv().is_err());
        s.video_consumed();
        assert_eq!(channels.ctrl.try_recv().unwrap(), small(ACK, 3));
        for (n, codec, w) in [
            (4, rgb, 2560),
            (5, 1, 2560),
            (6, rgb, 2560),
            (7, rgb, 2560),
            (8, rgb, 3840),
            (9, rgb, 3840),
        ] {
            assert!(s.queue_video(n, frame(n as u8, codec, w)).await.unwrap());
            if n == 6 || n == 9 {
                for i in n - 2..=n {
                    let mode = if i == 8 { None } else { Some(true) };
                    assert_eq!(
                        receive(mode),
                        i as u8,
                        "a codec change, size change or raw consumer must preserve order"
                    );
                    s.video_consumed();
                    assert_eq!(channels.ctrl.try_recv().unwrap(), small(ACK, i));
                }
            }
        }
        assert!(s.credits.lock().unwrap().is_empty());
        assert!(s.receive_media(Duration::ZERO, Some(true)).is_none());
    }

    #[test]
    fn credit_release_waits_for_decoder_and_preserves_order() {
        let (v, mut channels) = Session::new(false, CFG);
        for seq in 1..=4 {
            v.reserve_credit(seq).unwrap();
            if seq == 3 {
                v.complete_credit(true);
            }
        }
        assert!(channels.ctrl.try_recv().is_err());
        v.video_consumed();
        assert_eq!(channels.ctrl.try_recv().unwrap(), small(ACK, 1));
        assert!(channels.ctrl.try_recv().is_err());
        v.video_consumed();
        for i in [2, 3] {
            assert_eq!(channels.ctrl.try_recv().unwrap(), small(ACK, i));
        }
        v.video_consumed();
        assert_eq!(channels.ctrl.try_recv().unwrap(), small(ACK, 4));
        assert!(v.credits.lock().unwrap().is_empty());
        for i in 5..=68 {
            v.reserve_credit(i).unwrap();
        }
        assert!(v.reserve_credit(69).is_err());
    }
    #[tokio::test]
    async fn decoder_stall_is_bounded() {
        let (s, _ch) = Session::new(false, CFG);
        let f = || Frame {
            upload: Default::default(),
            width: 1280,
            height: 720,
            codec: 1,
            key: true,
            data: Bytes::from_static(&[0, 0, 1, 5]),
        };
        for _ in 0..3 {
            assert!(s.offer_frame(f()).await);
        }
        assert!(timeout(Duration::from_millis(5), s.queue_video(1, f()))
            .await
            .is_err());
        assert!(
            s.credits.lock().unwrap().is_empty(),
            "cancelled offer must release its reservation"
        );
        assert!(!timeout(Duration::from_millis(300), s.offer_frame(f()))
            .await
            .unwrap());
        let slot = async {
            // A short decoder stall should preserve the reference chain.
            tokio::time::sleep(Duration::from_millis(45)).await;
            s.media.lock().unwrap().try_recv().unwrap();
            s.space.notify_one();
        };
        let (ok, _) = tokio::join!(s.offer_frame(f()), slot);
        assert!(ok);
    }
    #[test]
    fn web_pacing_does_not_count_as_loss_but_rtt_still_matters() {
        let r = Rate::default();
        r.transport.store(3, Relaxed);
        r.target.store(20_000, Relaxed);
        let mut base = 8;
        for delay in [8, 8, 8] {
            r.rtt.store(delay, Relaxed);
            r.blocked.store(30, Relaxed);
            r.update(CFG, 1000, &mut base);
            assert_eq!(r.stats().blocked_ms, 300);
            // Browser ACK means handed to the local RTP packetizer, not a
            // network round trip. Only one subsequent encoded frame may wait.
            assert_eq!(r.stats().window, 1);
            assert_eq!(r.target.load(Relaxed), 20_000);
        }
        r.rtt.store(120, Relaxed);
        r.update(CFG, 1000, &mut base);
        assert!(r.target.load(Relaxed) < 20_000);
    }

    #[test]
    fn a_short_stall_does_not_collapse_the_bitrate() {
        let r = Rate::default();
        let mut base = 8;
        r.target.store(20_000, Relaxed);
        for delay in [47, 43, 51, 44, 42, 48, 47, 39, 40, 50, 41, 45] {
            r.rtt.store(delay, Relaxed);
            r.frames.store(55, Relaxed);
            r.blocked.store(1, Relaxed);
            r.update(CFG, 1000, &mut base);
        }
        assert_eq!(r.target.load(Relaxed), 20_000);
        assert!((5..=7).contains(&r.limit.load(Relaxed)));
        r.rtt.store(49, Relaxed);
        for _ in 0..4 {
            r.blocked.store(27, Relaxed);
            r.update(CFG, 1000, &mut base);
        }
        assert!(r.target.load(Relaxed) < 15000);
    }
    #[test]
    fn unused_capacity_is_not_a_reason_to_lower_quality() {
        let r = Rate::default();
        r.target.store(20_000, Relaxed);
        let mut base = 5;
        r.rtt.store(32, Relaxed);
        for _ in 0..10 {
            r.blocked.store(3, Relaxed);
            r.update(CFG, 1000, &mut base);
        }
        assert_eq!(r.target.load(Relaxed), 20_000);
        assert_eq!(r.stats().blocked_ms, 30);
    }
    #[test]
    fn congestion_backs_off_and_recovers() {
        let r = Rate::default();
        r.target.store(20000, Relaxed);
        let mut base = 15;
        r.rtt.store(115, Relaxed);
        r.update(CFG, 1000, &mut base);
        assert_eq!(r.target.load(Relaxed), 16400);
        for _ in 0..100 {
            r.update(CFG, 1000, &mut base);
        }
        assert_eq!(r.target.load(Relaxed), 2000);
        r.rtt.store(16, Relaxed);
        for _ in 0..100 {
            r.update(CFG, 1000, &mut base);
        }
        assert_eq!(r.target.load(Relaxed), 20000);
    }
    #[tokio::test]
    async fn five_bad_codes_never_reach_consent() {
        use std::net::TcpListener;
        let p = TcpListener::bind("127.0.0.1:0")
            .unwrap()
            .local_addr()
            .unwrap()
            .port();
        let (s, _ch) = Session::new(true, CFG);
        let both = async {
            let host = s.host_pair("", p, "11111111");
            let guest = async {
                let target = format!("127.0.0.1:{p}").parse().unwrap();
                for _ in 0..5 {
                    let mut w = net::connect_tcp(target, 0).await.unwrap();
                    assert!(Policy::default()
                        .authenticate_client(&mut w, target, "11111112")
                        .await
                        .is_err());
                }
            };
            let (result, ()) = tokio::join!(biased;host,guest);
            assert!(result.err().unwrap().to_string().contains("次数过多"));
            assert!(s
                .events
                .lock()
                .unwrap()
                .try_iter()
                .all(|e| matches!(e.kind, INFO | READY | LOCKOUT)));
            assert_eq!(s.wants(), 0);
        };
        timeout(Duration::from_secs(8), both).await.unwrap();
    }
}
