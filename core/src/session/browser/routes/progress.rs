//! Compare frames sent with the foreground player's presentation counter.
//! A heartbeat may fit through a network that drops full-size RTP packets.
use std::time::{Duration, Instant};

#[derive(Default)]
pub(super) struct Progress {
    shown: Option<(u32, Instant)>,
    sent: u32,
    last_sent: Option<Instant>,
    warned: bool,
}

impl Progress {
    pub fn sent(&mut self, now: Instant) {
        // Accumulated frames from before an idle desktop must not make
        // the very first new picture look like a long-running freeze.
        if self
            .last_sent
            .is_none_or(|at| now.saturating_duration_since(at) > Duration::from_millis(1400))
        {
            self.sent = 0;
            if let Some((_, start)) = &mut self.shown {
                *start = now;
            }
        }
        self.sent = self.sent.saturating_add(1);
        self.last_sent = Some(now);
    }
    // The sentinel suppresses checks during background playback or a
    // display change. React only to a fresh, matching challenge response.
    pub fn sample(&mut self, shown: u32, now: Instant) -> bool {
        if shown == u32::MAX || self.shown.is_none_or(|(old, _)| old != shown) {
            *self = Self {
                shown: (shown != u32::MAX).then_some((shown, now)),
                ..Self::default()
            };
        }
        if !self.warned && self.stalled(now) {
            self.warned = true;
            return true;
        }
        false
    }
    pub fn stalled(&self, now: Instant) -> bool {
        self.sent >= 6
            && self.shown.is_some_and(|(_, t)| {
                now.saturating_duration_since(t) >= Duration::from_millis(1800)
            })
            && self
                .last_sent
                .is_some_and(|at| now.saturating_duration_since(at) < Duration::from_millis(950))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn liveness_requires_new_pictures_when_media_keeps_flowing() {
        let mut p = Progress::default();
        let start = Instant::now();
        assert!(!p.sample(8, start));
        for n in 1..=10 {
            let t = start + Duration::from_millis(200 * n);
            p.sent(t);
            assert_eq!(p.sample(8, t), n == 10);
        }
        let t = start + Duration::from_secs(2);
        assert!(p.stalled(t));
        assert!(!p.sample(9, t));
        assert!(!p.stalled(t));
    }

    #[test]
    fn pause_background_and_static_desktops_do_not_force_changes() {
        let mut p = Progress::default();
        let start = Instant::now();
        p.sample(11, start);
        for _ in 0..20 {
            p.sent(start);
        }
        let now = start + Duration::from_secs(5);
        assert!(!p.sample(11, now));
        p.sent(now);
        assert!(!p.sample(11, now));
        assert!(!p.sample(u32::MAX, now));
        for i in 1..=30 {
            let t = now + Duration::from_secs(i);
            p.sent(t);
            assert!(!p.sample(u32::MAX, t));
        }
        assert!(!p.sample(11, now + Duration::from_secs(31)));
    }

    #[test]
    fn first_frame_can_recover_with_one_keyframe_per_second() {
        let mut p = Progress::default();
        let start = Instant::now();
        p.sample(0, start);
        for i in 1..=7 {
            let t = start + Duration::from_secs(i);
            p.sent(t);
            assert_eq!(p.sample(0, t), i == 6);
        }
        assert!(p.stalled(start + Duration::from_secs(7)));
    }
}
