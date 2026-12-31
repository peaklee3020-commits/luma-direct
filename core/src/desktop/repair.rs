//! A large page transition or a scroll during initial transfer may exceed
//! the normal raw patch size. Try one exact repaint against the same ordered
//! reference. Allow a few progressively smaller catch-up pictures. Sustained
//! scene changes and photographs still use the video encoder.
use super::{Base, ADVANCE, MIN_REFRESH};
use bytes::BufMut;
use std::time::{Duration, Instant};

pub(super) const FLAG: u32 = ADVANCE | (1 << 27);
pub(super) const MAX_BYTES: usize = 640 * 1024;
const ATTEMPTS: u8 = 8;
const MIN_INTERVAL: Duration = Duration::from_millis(120);

#[derive(Default)]
pub(super) struct Repairs {
    last: Option<Instant>,
    remaining: u8,
    previous_size: usize,
}

impl Repairs {
    pub(super) fn allowed(&self, now: Instant, budget: usize, moving: bool) -> bool {
        budget >= 20_000
            && self.last.is_none_or(|t| {
                let age = now.saturating_duration_since(t);
                age >= MIN_REFRESH || ((moving || self.remaining > 0) && age >= MIN_INTERVAL)
            })
    }
    pub(super) fn try_packet(
        &mut self,
        now: Instant,
        base: &Base,
        image: &Base,
        shift: Option<isize>,
    ) -> Option<Vec<u8>> {
        let fresh = self
            .last
            .is_none_or(|t| now.saturating_duration_since(t) >= MIN_REFRESH);
        let attempts = if fresh { ATTEMPTS } else { self.remaining };
        // The next band of a verified scroll can contain more text than
        // its predecessor. A bounded small packet can still replace a much
        // larger video key. Full repaints must keep shrinking.
        let small = if shift.is_some() { 96 * 1024 } else { 0 };
        let limit = if fresh {
            MAX_BYTES
        } else if self.remaining > 0 {
            self.previous_size.max(small)
        } else {
            small
        };
        self.last = Some(now);
        self.remaining = 0;
        let dict = zstd::dict::EncoderDictionary::copy(&crate::still::tiles::samples(base), 7);
        let data = crate::still::tiles::encode_shift(
            &image.pixels,
            image.w,
            image.h,
            Some(base),
            shift,
            Some(&dict),
        )
        .ok()?;
        if data.len() + 8 > limit {
            return None;
        }
        let mut packet = Vec::with_capacity(data.len() + 8);
        packet.put_u32(base.id);
        packet.put_u32(FLAG);
        packet.extend_from_slice(&data);
        self.previous_size = packet.len() * 15 / 16;
        self.remaining = attempts.saturating_sub(1);
        Some(packet)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_small_scroll_can_follow_an_even_smaller_one_without_forcing_a_video_key() {
        let now = Instant::now();
        let mut repairs = Repairs {
            last: Some(now),
            remaining: 0,
            previous_size: 12,
        };
        let base = Base {
            id: 5,
            w: 2560,
            h: 128,
            pixels: vec![0; 2560 * 128 * 4].into(),
        };
        let mut next = base.pixels.to_vec();
        for (i, p) in next[..2560 * 4 * 12]
            .as_chunks_mut::<4>()
            .0
            .iter_mut()
            .enumerate()
        {
            p.copy_from_slice(&[i as u8, 127, 21, 255]);
        }
        let image = Base {
            id: 6,
            pixels: next.into(),
            ..base.clone()
        };
        let later = now + MIN_INTERVAL;
        assert!(!repairs.allowed(later, 24000, false));
        assert!(repairs.allowed(later, 24000, true));
        let packet = repairs.try_packet(later, &base, &image, Some(-12)).unwrap();
        assert!((13..=96 * 1024).contains(&packet.len()));
        assert!(!repairs.allowed(later, 24000, true));
        assert!(!repairs.allowed(later + MIN_INTERVAL, 24000, false));
    }

    #[test]
    fn ordinary_frames_and_sustained_scene_changes_cannot_borrow_repaint_bytes() {
        let now = Instant::now();
        let mut repairs = Repairs::default();
        let base = Base {
            id: 4,
            w: 2560,
            h: 32,
            pixels: vec![0; 2560 * 32 * 4].into(),
        };
        let image = Base {
            id: 5,
            pixels: vec![7; 2560 * 32 * 4].into(),
            ..base.clone()
        };
        assert!(!repairs.allowed(now, 10_000, false));
        assert!(repairs.allowed(now, 24_000, false));
        assert!(repairs.try_packet(now, &base, &image, None).is_some());
        assert!(!repairs.allowed(now + Duration::from_millis(60), 120_000, false));
        let next = now + MIN_INTERVAL;
        assert!(repairs.allowed(next, 24_000, false));
        assert!(repairs.try_packet(next, &base, &image, None).is_none());
        assert!(!repairs.allowed(next + MIN_INTERVAL, 120_000, false));
        assert!(repairs.allowed(next + MIN_REFRESH, 24_000, false));
    }
}
