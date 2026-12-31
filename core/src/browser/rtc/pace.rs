//! Keep a complete hardware-encoded IDR from reaching the UDP socket in a
//! single burst. Use a virtual finish time, no per-packet timer or thread.
use std::{
    cell::Cell,
    time::{Duration, Instant},
};

#[derive(Clone, Copy)]
struct Mark {
    at: Instant,
    bytes: u64,
    id: u32,
}

pub(super) struct Pacer {
    finish: Cell<Instant>,
    bytes: Cell<u64>,
    kbps: u32,
    ceiling: u32,
    capacity: u32,
    sent: Option<Mark>,
    received: Option<(Mark, Instant)>,
    floor: Duration,
    recent_floor: Duration,
    epoch: Instant,
    reduced_until: Instant,
    recovery: u8,
}

impl Pacer {
    pub fn new(now: Instant) -> Self {
        Self {
            finish: Cell::new(now),
            bytes: Cell::new(0),
            kbps: 26_000,
            ceiling: 26_000,
            capacity: 42_000,
            sent: None,
            received: None,
            floor: Duration::MAX,
            recent_floor: Duration::MAX,
            epoch: now,
            reduced_until: now,
            recovery: 0,
        }
    }

    pub fn rate(&mut self, target: u32, first: bool) {
        // Control only the spacing of packets. The encoder keeps its requested
        // resolution, quantizer settings and independent rate control.
        self.ceiling = if first {
            target.clamp(12_000, 38_000)
        } else {
            target.clamp(5_000, 150_000) * 7 / 5
        };
        self.kbps = self.ceiling.min(self.capacity);
    }

    // An eight-byte echo samples the same egress link as the picture. No
    // padding, clocks, addresses or desktop data are sent. Silence on idle
    // desktops, and at most one outstanding probe per session.
    pub fn probe(&mut self, now: Instant) -> Option<[u8; 8]> {
        let bytes = self.bytes.get();
        let mut id = 1;
        if let Some(last) = self.sent {
            let age = now.saturating_duration_since(last.at);
            if age < Duration::from_millis(32) || bytes - last.bytes < 32 * 1024 {
                return None;
            }
            if self.received.is_none_or(|(p, _)| p.id != last.id)
                && age < Duration::from_millis(400)
            {
                return None;
            }
            id = last.id.wrapping_add(1);
        }
        self.sent = Some(Mark { at: now, bytes, id });
        let mut msg = *b"LDT1....";
        msg[4..].copy_from_slice(&id.to_be_bytes());
        Some(msg)
    }

    pub fn echo(&mut self, now: Instant, echo: &[u8]) {
        let Some(mark) = self.sent else { return };
        if !echo.starts_with(b"LDT1")
            || echo[4..] != mark.id.to_be_bytes()
            || self.received.is_some_and(|(p, _)| p.id == mark.id)
        {
            return;
        }
        let rtt = now.saturating_duration_since(mark.at);
        let previous = self.received.replace((mark, now));
        if rtt > Duration::from_millis(350) {
            return;
        }
        // Age out the old route's minimum. Keep one preceding interval so
        // a busy burst crossing a boundary cannot set a new baseline.
        let age = now.saturating_duration_since(self.epoch);
        if age >= Duration::from_secs(5) {
            self.floor = if age >= Duration::from_secs(10) {
                Duration::MAX
            } else {
                self.recent_floor
            };
            self.recent_floor = Duration::MAX;
            self.epoch = now;
        }
        self.recent_floor = self.recent_floor.min(rtt);
        self.floor = self.floor.min(rtt);
        let Some((last, arrival)) = previous else {
            return;
        };
        let interval = mark.at.saturating_duration_since(last.at);
        if interval > Duration::from_millis(200) || interval.is_zero() {
            return;
        }
        let queued = rtt - self.floor;
        let sent = mark.bytes - last.bytes;
        let kbps =
            |span: Duration| (sent * 8000 / span.as_micros().max(1) as u64).min(500_000) as u32;
        let load = kbps(interval);
        // Increase only when the last rate was actually exercised. An
        // almost static desktop is not evidence for a faster uplink.
        let recent = arrival
            .saturating_duration_since(last.at)
            .saturating_sub(self.floor);
        let busy = load >= self.kbps * 3 / 4;
        let growing = queued >= Duration::from_millis(4);
        if busy && growing && recent >= Duration::from_millis(4) {
            // Do not compound reductions while the old queue drains.
            if now >= self.reduced_until && queued + Duration::from_millis(2) >= recent {
                let drain = kbps(now.saturating_duration_since(arrival));
                let lower = self.kbps * 87 / 100;
                self.capacity = (drain * 96 / 100)
                    .clamp(lower, self.kbps * 95 / 100)
                    .max(8_000);
                self.reduced_until = now + Duration::from_millis(90);
                self.recovery = 12;
            }
        } else if busy && queued <= Duration::from_millis(3) && self.kbps < self.ceiling {
            let divisor = if self.recovery > 0 { 120 } else { 15 };
            self.recovery = self.recovery.saturating_sub(1);
            self.capacity = (self.capacity + self.capacity / divisor).min(210_000);
        }
        self.kbps = self.capacity.min(self.ceiling);
    }

    fn duration(&self, bytes: usize) -> Duration {
        Duration::from_nanos(bytes as u64 * 8_000_000 / u64::from(self.kbps))
    }

    pub fn permit(&self, now: Instant, payload: usize) -> Option<Instant> {
        // Include IPv4 and UDP overhead. Idle time cannot accumulate credit.
        let end = self.finish.get().max(now) + self.duration(payload + 28);
        let burst = (self.kbps as usize / 3).clamp(24 * 1024, 48 * 1024);
        (end - now <= self.duration(burst)).then_some(end)
    }

    // A socket returning WouldBlock has not spent any of the allowance.
    pub fn commit(&self, until: Instant, payload: usize) {
        self.finish.set(until);
        self.bytes.set(self.bytes.get() + (payload + 28) as u64);
    }
}

// RTP/RTCP mux. Preserve transport-wide sequence order across video,
// retransmissions and Opus. RTCP, STUN and DTLS/SCTP need no media credit.
pub(super) fn is_rtp(packet: &[u8]) -> bool {
    packet.len() >= 12 && packet[0] & 0xc0 == 0x80 && !(192..=223).contains(&packet[1])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_full_link_slows_bursts_without_changing_the_video_budget() {
        let mut p = Pacer::new(Instant::now());
        let start = Instant::now();
        p.rate(100_000, true);
        let echo = p.probe(start).unwrap();
        p.echo(start + Duration::from_millis(9), &echo);
        p.rate(100_000, false);
        assert!(p.kbps < 60_000);
        // Unanswered or old echoes cannot be used twice. Idle has no probes.
        p.echo(start + Duration::from_millis(700), &echo);
        assert!(p.probe(start + Duration::from_millis(700)).is_none());
        let initial = p.kbps;
        let mut t = start;
        for delay in [10, 9, 10, 11, 10, 11, 10, 9] {
            t += Duration::from_millis(40);
            p.commit(t, 220_000);
            let mark = p.probe(t).unwrap();
            p.echo(t + Duration::from_millis(delay), &mark);
        }
        let fast = p.kbps;
        assert!(fast > initial && fast <= 140_000);
        t += Duration::from_millis(40);
        p.commit(t, 380_000);
        let mark = p.probe(t).unwrap();
        p.echo(t + Duration::from_millis(23), &mark);
        assert_eq!(p.kbps, fast);
        t += Duration::from_millis(40);
        p.commit(t, 380_000);
        let mark = p.probe(t).unwrap();
        p.echo(t + Duration::from_millis(28), &mark);
        assert!(p.kbps < fast);
        let lower = p.kbps;
        p.echo(t + Duration::from_millis(36), &mark);
        p.echo(t + Duration::from_millis(41), b"");
        assert_eq!(p.kbps, lower);
        assert_eq!(p.ceiling, 140_000);
    }

    #[test]
    fn refresh_latency_floor_after_an_idle_path_change() {
        let start = Instant::now();
        let mut p = Pacer::new(start);
        p.rate(100_000, false);
        let mark = p.probe(start).unwrap();
        p.echo(start + Duration::from_millis(3), &mark);
        let mut t = start + Duration::from_secs(14);
        let initial = p.kbps;
        for _ in 0..6 {
            t += Duration::from_millis(60);
            p.commit(t, 450_000);
            let msg = p.probe(t).unwrap();
            p.echo(t + Duration::from_millis(31), &msg);
        }
        assert!(p.kbps > initial);
        assert_eq!(p.floor, Duration::from_millis(31));
    }

    #[test]
    fn a_single_delayed_browser_callback_does_not_collapse_a_fast_link() {
        let start = Instant::now();
        let mut p = Pacer::new(start);
        p.rate(100_000, false);
        let mut t = start;
        for _ in 0..12 {
            p.commit(t, 500_000);
            let mark = p.probe(t).unwrap();
            p.echo(t + Duration::from_millis(10), &mark);
            t += Duration::from_millis(40);
        }
        let previous = p.kbps;
        for ms in [17, 18, 17, 16] {
            p.commit(t, 500_000);
            let mark = p.probe(t).unwrap();
            p.echo(t + Duration::from_millis(ms), &mark);
            t += Duration::from_millis(40);
        }
        assert!(p.kbps < previous && p.kbps >= previous * 87 / 100);
    }

    #[test]
    fn pacing_only_applies_to_media() {
        for (first, second, media) in [
            (0x80, 96, true),
            (0x90, 0x80 | 102, true),
            (0x80, 111, true),
            (0x81, 200, false),
            (0x81, 206, false),
            (22, 0xfe, false),
            (0, 1, false),
        ] {
            let mut packet = [0; 12];
            packet[..2].copy_from_slice(&[first, second]);
            assert_eq!(is_rtp(&packet), media);
            assert!(!is_rtp(&packet[..11]));
        }
    }

    #[test]
    fn idle_credit_is_bounded_and_failed_sends_are_free() {
        let start = Instant::now();
        let mut pacer = Pacer::new(start);
        pacer.rate(26_000, true);
        assert_eq!(pacer.kbps, 26_000);
        for now in [start, start + Duration::from_secs(100)] {
            for _ in 0..20 {
                let due = pacer.permit(now, 1172).unwrap();
                assert_eq!(pacer.permit(now, 1172), Some(due));
                pacer.commit(due, 1172);
            }
            assert!(pacer.permit(now, 1172).is_none());
            assert!(pacer.permit(now + Duration::from_millis(1), 1172).is_some());
        }
        pacer.rate(40_000, false);
        assert_eq!(pacer.kbps, 42_000);
        assert_eq!(pacer.duration(5250), Duration::from_millis(1));
    }
}
