//! Native 2K/4K paths. The viewer returns credit after handling the picture.
//! A full credit window alone therefore says nothing about packet loss.
use super::*;

// A scroll alternates rows of whitespace and glyphs. A hard bytes-per-frame
// ceiling drops the exact reference on the first dense line even when the
// average fits. Allow a short burst, then charge the actual encoded bytes.
#[derive(Default)]
pub(super) struct PatchBudget {
    bytes: usize,
    updated: Option<Instant>,
}
impl PatchBudget {
    pub(super) fn available(&mut self, kbps: u32, now: Instant) -> usize {
        const BURST_US: u128 = 96_000;
        let elapsed = self.updated.replace(now).map_or(BURST_US, |t| {
            now.saturating_duration_since(t).as_micros().min(BURST_US)
        });
        let allowance = |micros: u128| (u128::from(kbps) * micros / 8_000).min(128 * 1024) as usize;
        self.bytes = (self.bytes + allowance(elapsed)).min(allowance(BURST_US));
        self.bytes
    }
    pub(super) fn charge(&mut self, bytes: usize) {
        self.bytes = self.bytes.saturating_sub(bytes);
    }
}

// At most 26 video credits plus two native encoder completions can be
// outstanding. Store byte counts only. A later wrap or a reset can never
// confirm a different frame, even if it reuses this slot.
#[derive(Default)]
pub(super) struct Transfers(std::sync::Mutex<[Transfer; 32]>);
#[derive(Default)]
struct Transfer {
    seq: u32,
    total: u32,
    high_water: u32,
}
impl Transfers {
    // A queue of several 4K video packets can represent seconds of traffic
    // even when it has plenty of decoder credits left. Bound both costs.
    pub(super) fn stalled(
        &self,
        sent: u32,
        pending: u32,
        kbps: u32,
        window: u32,
        fps: u32,
    ) -> bool {
        let limit = (u64::from(kbps) * 125 * u64::from(window) / u64::from(fps.max(1)))
            .clamp(48 * 1024, 3 * 1024 * 1024);
        let slots = self.0.lock().unwrap();
        let mut total = 0;
        for n in 0..pending.min(slots.len() as u32) {
            let seq = sent.wrapping_sub(n);
            let frame = &slots[seq as usize % slots.len()];
            if frame.seq == seq {
                total += u64::from(frame.total);
                if total >= limit {
                    return true;
                }
            }
        }
        false
    }
    pub(super) fn start(&self, seq: u32, total: u32) {
        self.0.lock().unwrap()[seq as usize % 32] = Transfer {
            seq,
            total,
            high_water: 0,
        };
    }
    pub(super) fn note(&self, seq: u32, received: u32, sent: u32, acked: u32) -> Result<u32> {
        let mut slots = self.0.lock().unwrap();
        let frame = &mut slots[seq as usize % 32];
        ensure!(
            seq != 0
                && frame.seq == seq
                && frame.total > PROGRESS_MIN as u32
                && (1..=sent.wrapping_sub(acked)).contains(&seq.wrapping_sub(acked))
                && received >= frame.high_water + PROGRESS_STEP as u32
                && received < frame.total,
            "画面传输进度错误"
        );
        frame.high_water = received;
        Ok(frame.total)
    }
    pub(super) fn clear(&self) {
        *self.0.lock().unwrap() = Default::default();
    }
}

// Count bytes between authenticated progress reports, excluding connection
// setup, first-frame compression, one RTT and the viewer's startup costs.
// Only constrain the initial adaptive burst when a substantial transfer took
// long enough to measure. The regular controller can probe upward afterwards.
#[derive(Default)]
pub(super) struct Opening {
    first: Option<(u32, Instant)>,
    observed: Option<u32>,
}
impl Opening {
    pub(super) fn progress(&mut self, bytes: u32, now: Instant) {
        let (start, when) = *self.first.get_or_insert((bytes, now));
        let elapsed = now.saturating_duration_since(when).as_millis();
        let sent = bytes.saturating_sub(start);
        if sent >= 256 * 1024 && elapsed >= 750 {
            self.observed = Some((u128::from(sent) * 8 / elapsed) as u32);
        }
    }
    pub(super) fn finish(&self, rate: &Rate, config: Config) {
        if config.flags & ADAPTIVE != 0 {
            if let Some(kbps) = self.observed {
                rate.target.fetch_min((2 * kbps).max(2000), Relaxed);
            }
        }
    }
}

// Relate the existing in-order TCP heartbeats to the number of bytes
// between them. A socket write can complete long before those bytes reach
// the other endpoint. Peak delays can disappear between two meter ticks.
#[derive(Default)]
pub(super) struct TcpMeter(std::sync::Mutex<Echoes>);
#[derive(Default)]
struct Echoes {
    waiting: VecDeque<(u32, u64)>,
    previous: Option<(u32, u32, u64)>,
    drain: Option<u32>,
    minimum: Option<u32>,
}
impl TcpMeter {
    pub(super) fn reset(&self) {
        *self.0.lock().unwrap() = Echoes::default();
    }
    pub(super) fn ping(&self, when: u32, written: u64) {
        let mut m = self.0.lock().unwrap();
        if m.waiting.len() == 8 {
            m.waiting.pop_front();
        }
        m.waiting.push_back((when, written));
    }
    pub(super) fn pong(&self, stamp: u32, now: u32) {
        let mut m = self.0.lock().unwrap();
        let Some((sent, total)) = m.waiting.front().copied() else {
            return;
        };
        if sent != stamp {
            return;
        }
        m.waiting.pop_front();
        let rtt = now.wrapping_sub(stamp).clamp(1, 9999);
        m.minimum = Some(m.minimum.unwrap_or(rtt).min(rtt));
        let Some((last, then, before)) = m.previous.replace((sent, now, total)) else {
            return;
        };
        let issue = sent.wrapping_sub(last);
        let elapsed = now.wrapping_sub(then);
        let bytes = total.saturating_sub(before);
        // Ignore sparse updates, ordinary scheduling jitter, long sleeps
        // and decoder startup without appreciable traffic. Two echoes
        // bracket at least 256 KiB written on this connection only.
        if !(250..=1600).contains(&issue)
            || elapsed > 3200
            || elapsed < issue + 150
            || bytes < 256 * 1024
        {
            return;
        }
        let kbps = (bytes.saturating_mul(8) / u64::from(elapsed)).min(1_000_000) as u32;
        m.drain = Some(m.drain.unwrap_or_default().max(kbps));
    }
    fn take(&self) -> (Option<u32>, Option<u32>) {
        let mut m = self.0.lock().unwrap();
        (m.minimum.take(), m.drain.take())
    }
}

#[derive(Default, Copy, Clone)]
struct Path {
    rtt: u32,
    base: u32,
    lossy: bool,
    wire: u32,
}

#[derive(Default)]
pub(super) struct Controller {
    previous: quinn::PathStats,
    switches: u32,
    baseline: u32,
    pressure: u32,
    last_tx: u64,
    last_used: u32,
}
impl Controller {
    fn measure(&mut self, q: &quinn::Connection, elapsed: u32) -> Path {
        let current = q.stats();
        let p = current.path;
        let delta = current.udp_tx.bytes.saturating_sub(self.last_tx);
        self.last_tx = current.udp_tx.bytes;
        let wire = (delta.saturating_mul(8) / u64::from(elapsed.max(1))).min(1_000_000) as u32;
        let old = std::mem::replace(&mut self.previous, p);
        let packets = p.sent_packets.saturating_sub(old.sent_packets);
        let lost = p.lost_packets.saturating_sub(old.lost_packets);
        let ms = |d: Duration| d.as_millis().clamp(1, 5000) as u32;
        Path {
            wire,
            rtt: ms(p.rtt),
            base: ms(p.min_rtt),
            lossy: lost >= 3 && lost.saturating_mul(100) >= packets,
        }
    }
    pub(super) fn update(
        &mut self,
        rate: &Rate,
        config: Config,
        viewer: Stats,
        quic: Option<&quinn::Connection>,
        elapsed: u32,
    ) {
        let path = quic.map(|q| self.measure(q, elapsed));
        self.apply(rate, config, viewer, path, elapsed)
    }
    fn apply(
        &mut self,
        rate: &Rate,
        config: Config,
        viewer: Stats,
        path: Option<Path>,
        elapsed: u32,
    ) {
        let blocked = rate.sample(elapsed);
        let app = rate.rtt.load(Relaxed);
        let rtt = path.map_or(app, |p| p.rtt);
        let (tcp_min, drain) = if path.is_none() {
            rate.tcp.take()
        } else {
            (None, None)
        };
        // We retain a QUIC connection across physical path changes. Its
        // lifetime minimum and previous queue pressure are no longer the
        // new path's baseline. Byte and packet counters remain cumulative.
        let changed = path.is_some() && self.switches != viewer.switches;
        if changed {
            self.switches = viewer.switches;
            self.baseline = 0;
            self.pressure = 0;
            self.last_used = 0;
        }
        let minimum = path.map_or(tcp_min.unwrap_or(app), |p| {
            if viewer.switches == 0 {
                p.base.min(rtt)
            } else if viewer.route_rtt_us > 0 {
                viewer.route_rtt_us.div_ceil(1000)
            } else {
                rtt
            }
        });
        if minimum > 0 {
            self.baseline = if self.baseline == 0 {
                minimum
            } else {
                self.baseline.min(minimum)
            };
        }
        let base = if self.baseline == 0 {
            35
        } else {
            self.baseline
        };
        // Use service time of real output only. Synthetic frames, idle
        // desktops and a minimized viewer cannot throttle the next motion.
        let us = viewer.viewer_work_us;
        let stalled = blocked.saturating_mul(100) / elapsed.max(1) >= 12;
        let busy = viewer.viewer_fps > 0
            && us.saturating_mul(config.fps) > 1_100_000
            && (stalled || us.saturating_mul(viewer.viewer_fps) >= 550_000);
        let speed = if busy {
            1_000_000u32.div_ceil(us).max(8).min(config.fps)
        } else {
            config.fps
        };
        // Allow one decoding slot and one capture slot. Never size the
        // pipeline for all the delay caused by its own queue.
        let travel = if rtt == 0 {
            base
        } else {
            rtt.min(base + if busy { 15 } else { 32 })
        }
        .min(320);
        let window = (speed * travel).div_ceil(1000) + 2;
        rate.limit.store(window.clamp(3, 26), Relaxed);
        if config.flags & ADAPTIVE == 0 {
            return;
        }

        // QUIC exposes path RTT without ordered-stream head-of-line delay.
        // TCP has only application echoes. Require sustained byte demand
        // there before interpreting extra presentation time as congestion.
        let extra = rtt.saturating_sub(base);
        let used = rate.kbps.load(Relaxed);
        let previous = std::mem::replace(&mut self.last_used, used);
        let loss = !changed && path.is_some_and(|p| p.lossy);
        let growing = extra > (base / 4).clamp(18, 50) && (used >= 1500 || stalled && !busy);
        let heavy =
            loss || (extra > (base / 2).clamp(40, 90) && (used >= 2500 || stalled && !busy));
        self.pressure = if growing || heavy {
            self.pressure.saturating_add(1)
        } else {
            0
        };
        let cap = config.mbps * 1000;
        let current = rate.target.load(Relaxed);
        let next = if loss || (heavy && self.pressure >= 2) {
            // A congested stream can enqueue a whole keyframe locally.
            // Bound the next target with bytes actually transmitted, only
            // when both timing/loss and a meaningful sample corroborate it.
            let upper = match path {
                Some(p) if p.wire >= 2000 && self.pressure >= 2 => p.wire.saturating_mul(3) / 2,
                // TCP counts complete writes, including bytes buffered by the
                // OS. Once two busy intervals confirm a growing queue, use
                // the slower interval plus headroom to drain that buffer.
                // A sparse desktop or a single delayed echo gets no cap.
                None if self.pressure >= 2 && used.min(previous) >= 3000 => {
                    used.min(previous).saturating_mul(5) / 4
                }
                _ => current,
            };
            (current * 82 / 100).min(upper)
        } else if self.pressure >= 2 {
            current * 92 / 100
        } else if growing || heavy || used < current / 5 && busy {
            current
        } else {
            // Probe up in bounded steps, so a single easy second can't
            // triple the offered rate on the next camera movement.
            current + (current / 10).max(500).min(cap / 16)
        };
        let next = drain.map_or(next, |estimate| next.min(estimate * 3 / 2));
        rate.target.store(next.clamp(2000, cap), Relaxed);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const UHD: Config = Config {
        platform: 2,
        max_edge: 3840,
        mbps: 100,
        fps: 60,
        codec: 1,
        flags: ADAPTIVE | SHARP,
    };

    #[test]
    fn credit_also_accounts_for_the_size_of_frames_in_transit() {
        let queue = Transfers::default();
        for seq in [u32::MAX, 0, 1] {
            queue.start(seq, 40_000);
        }
        assert!(queue.stalled(1, 2, 2_000, 10, 60));
        assert!(!queue.stalled(1, 2, 100_000, 10, 60));
        assert!(!queue.stalled(1, 1, 2_000, 10, 60));
        assert!(queue.note(1, PROGRESS_STEP as u32, 1, 0).is_err());
        queue.start(2, 512 * 1024);
        assert_eq!(queue.note(2, 65536, 2, 1).unwrap(), 512 * 1024);
        queue.clear();
        assert!(queue.note(2, 131072, 2, 1).is_err());
        assert!(!queue.stalled(2, 2, 2_000, 10, 60));
    }

    #[test]
    fn only_a_sustained_opening_transfer_limits_the_first_adaptive_burst() {
        let start = Instant::now();
        let mut sample = Opening::default();
        let r = Rate::default();
        r.target.store(100000, Relaxed);
        sample.progress(65536, start);
        sample.progress(65536 + 400000, start + Duration::from_millis(50));
        sample.finish(&r, UHD);
        assert_eq!(r.target.load(Relaxed), 100000);
        sample.progress(65536 + 500000, start + Duration::from_millis(2000));
        sample.finish(
            &r,
            Config {
                flags: SHARP,
                ..UHD
            },
        );
        assert_eq!(r.target.load(Relaxed), 100000);
        sample.finish(&r, UHD);
        assert_eq!(r.target.load(Relaxed), 4000);
        r.target.store(2500, Relaxed);
        sample.finish(&r, UHD);
        assert_eq!(r.target.load(Relaxed), 2500);
    }

    fn replay(
        ctrl: &mut Controller,
        rate: &Rate,
        slow: bool,
        path: Option<Path>,
        delay: u32,
        config: Config,
    ) -> Stats {
        rate.rtt.store(delay, Relaxed);
        rate.transport
            .store(if path.is_some() { 1 } else { 2 }, Relaxed);
        let (fps, us) = if slow { (28, 34600) } else { (59, 4500) };
        rate.frames.store(fps, Relaxed);
        rate.bytes
            .store(if slow { 244_000 } else { 1_180_000 }, Relaxed);
        rate.blocked.store(if slow { 29 } else { 1 }, Relaxed);
        let sample = Stats {
            viewer_fps: fps,
            viewer_decoded: fps,
            viewer_work_us: us,
            ..Stats::default()
        };
        ctrl.apply(rate, config, sample, path, 1000);
        rate.stats()
    }
    #[test]
    fn changing_physical_route_relearns_the_latency_floor_once() {
        let mut ctrl = Controller::default();
        let rate = Rate::default();
        rate.target.store(100_000, Relaxed);
        let mut step = |switches, ms| {
            rate.bytes.store(1_180_000, Relaxed);
            ctrl.apply(
                &rate,
                UHD,
                Stats {
                    switches,
                    route_rtt_us: ms * 1000,
                    ..Default::default()
                },
                Some(Path {
                    rtt: ms,
                    base: 1,
                    wire: 9600,
                    lossy: false,
                }),
                1000,
            );
            rate.target.load(Relaxed)
        };
        step(0, 1);
        for _ in 0..4 {
            assert_eq!(
                step(1, 92),
                100_000,
                "new path punished for old QUIC minimum"
            );
        }
        step(1, 230);
        assert!(
            step(1, 230) < 100_000,
            "persistent congestion must still back off"
        );
    }
    #[test]
    fn a_busy_viewer_should_not_destroy_text_quality() {
        let mut ctrl = Controller::default();
        let rate = Rate::default();
        rate.target.store(20_600, Relaxed);
        let clear = Some(Path {
            rtt: 96,
            base: 90,
            wire: 0,
            lossy: false,
        });
        let mut s = Stats::default();
        for _ in 0..20 {
            s = replay(&mut ctrl, &rate, true, clear, 197, UHD);
        }
        assert!(s.target_kbps >= 20600, "{}", s.target_kbps);
        assert!((4..=5).contains(&s.window), "{}", s.window);
        // When exact frames replace slow video, release the decoder limit.
        s = replay(&mut ctrl, &rate, false, clear, 100, UHD);
        assert!((7..=9).contains(&s.window), "{}", s.window);
    }
    #[test]
    fn fresh_text_can_borrow_unused_bytes_but_not_a_whole_seconds_capacity() {
        let mut budget = PatchBudget::default();
        let start = Instant::now();
        let available = budget.available(6_000, start);
        assert!((25_000..=75_000).contains(&available));
        // A line reveal takes more than a single 12.5 kB frame. Spending
        // it now must reduce the budget for the next picture.
        budget.charge(23_000);
        assert_eq!(budget.available(6_000, start), available - 23_000);
        assert_eq!(
            budget.available(6_000, start + Duration::from_millis(20)),
            available - 8_000
        );
        assert_eq!(
            budget.available(6_000, start + Duration::from_secs(2)),
            available
        );
        assert!(budget.available(2_000, start + Duration::from_secs(3)) <= 25_000);
        budget.charge(usize::MAX);
        assert_eq!(budget.available(2_000, start + Duration::from_secs(3)), 0);
        assert_eq!(
            budget.available(100_000, start + Duration::from_secs(5)),
            128 * 1024
        );
    }
    #[test]
    fn the_first_slow_tcp_picture_cannot_inflate_the_startup_window() {
        let mut ctrl = Controller::default();
        let rate = Rate::default();
        rate.target.store(100_000, Relaxed);
        rate.tcp.ping(0, 0);
        rate.tcp.pong(0, 100);
        rate.tcp.ping(500, 700_000);
        rate.tcp.pong(500, 1000);
        let s = replay(&mut ctrl, &rate, false, None, 500, UHD);
        assert!((7..=10).contains(&s.window), "{}", s.window);
    }
    #[test]
    fn tcp_drain_distinguishes_a_burst_from_jitter_and_an_idle_viewer() {
        let mut ctrl = Controller::default();
        let rate = Rate::default();
        rate.target.store(100_000, Relaxed);
        replay(&mut ctrl, &rate, false, None, 100, UHD);
        let feed = |a, b, sent| {
            rate.tcp.ping(a, sent);
            rate.tcp.pong(a, b);
        };
        feed(0, 100, 0);
        // A slow echo with almost no payload and a large picture that
        // arrives on time both leave the selected profile intact.
        feed(500, 970, 2500);
        feed(1000, 1100, 2500);
        feed(1500, 1600, 752500);
        assert_eq!(
            replay(&mut ctrl, &rate, false, None, 103, UHD).target_kbps,
            100_000
        );
        // Simulate a 750 kB keyframe that occupied the path for 750 ms.
        // The last ping has recovered by the end of the reporting interval.
        rate.tcp.ping(2000, 1_502_500);
        rate.tcp.pong(2100, 2300);
        rate.tcp.pong(2000, 2350);
        feed(2500, 2600, 1_552_500);
        let drain = replay(&mut ctrl, &rate, false, None, 100, UHD);
        assert!(
            (8_000..=14_000).contains(&drain.target_kbps),
            "{}",
            drain.target_kbps
        );
        assert!(replay(&mut ctrl, &rate, false, None, 100, UHD).target_kbps > drain.target_kbps);
        feed(3000, 3400, 2_352_500);
        rate.tcp.reset();
        rate.target.store(100_000, Relaxed);
        assert_eq!(
            replay(&mut ctrl, &rate, false, None, 100, UHD).target_kbps,
            100_000
        );
    }
    #[test]
    fn tcp_standing_queue_uses_sustained_bytes_not_the_profile_peak() {
        let mut ctrl = Controller::default();
        let rate = Rate::default();
        rate.target.store(100_000, Relaxed);
        replay(&mut ctrl, &rate, false, None, 100, UHD);
        // A slow viewer on a quiet link is not congestion, nor is a
        // single echo delayed by a keyframe.
        assert_eq!(
            replay(&mut ctrl, &rate, false, None, 273, UHD).target_kbps,
            100_000
        );
        let queued = replay(&mut ctrl, &rate, false, None, 304, UHD);
        assert!(
            (9_000..=16_000).contains(&queued.target_kbps),
            "{}",
            queued.target_kbps
        );
        let recovered = replay(&mut ctrl, &rate, false, None, 105, UHD);
        assert!(recovered.target_kbps > queued.target_kbps);
    }
    #[test]
    fn continued_path_congestion_reduces_target_and_recovers_smoothly() {
        let mut ctrl = Controller::default();
        let rate = Rate::default();
        rate.target.store(20_600, Relaxed);
        let congested = Some(Path {
            rtt: 182,
            base: 70,
            wire: 8400,
            lossy: true,
        });
        for _ in 0..4 {
            replay(&mut ctrl, &rate, false, congested, 193, UHD);
        }
        assert!(rate.target.load(Relaxed) < 13000);
        rate.target.store(2000, Relaxed);
        let s = replay(
            &mut ctrl,
            &rate,
            false,
            Some(Path {
                rtt: 72,
                base: 70,
                wire: 0,
                lossy: false,
            }),
            72,
            UHD,
        );
        assert!((2100..=2600).contains(&s.target_kbps), "{}", s.target_kbps);
        let fixed = Config {
            flags: SHARP,
            ..UHD
        };
        rate.target.store(100_000, Relaxed);
        for _ in 0..3 {
            let s = replay(&mut ctrl, &rate, false, congested, 260, fixed);
            assert_eq!(s.target_kbps, 100000);
        }
    }
    #[test]
    fn tcp_busy_viewer_uses_its_own_service_time() {
        let mut ctrl = Controller::default();
        let rate = Rate::default();
        rate.target.store(64_000, Relaxed);
        let cfg = Config {
            max_edge: 2560,
            mbps: 64,
            ..UHD
        };
        replay(&mut ctrl, &rate, false, None, 90, cfg);
        for _ in 0..10 {
            let s = replay(&mut ctrl, &rate, true, None, 94, cfg);
            assert!((4..=5).contains(&s.window));
            assert_eq!(s.target_kbps, 64_000);
        }
    }
}
