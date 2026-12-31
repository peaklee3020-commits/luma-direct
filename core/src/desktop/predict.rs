//! Prediction is local only and never modifies the stream's reference image.
use super::*;
use crate::protocol::Frame;
pub const PREDICTED: u32 = 5;
pub const RESTORE: u32 = 6;
// Each range is a verified copy from the previous exact image. Limit the
// optional motion model independently of the maximum valid wire patch.
const MAX_RUNS: usize = 8192;
#[derive(Default)]
pub(super) struct Scroll {
    runs: Vec<(usize, usize, usize, usize)>,
}
impl Scroll {
    pub(super) fn push(&mut self, y: usize, sy: usize, x: usize, width: usize) {
        if self.runs.len() <= MAX_RUNS {
            self.runs.push((y, sy, x, width));
        }
    }
    fn shift(&self) -> Option<isize> {
        if !(16..=MAX_RUNS).contains(&self.runs.len()) {
            return None;
        }
        let (dst, src, left, width) = self.runs[0];
        let dy = src as isize - dst as isize;
        if !(1..=40).contains(&dy.unsigned_abs()) {
            return None;
        }
        // Copy commands describe a delta, not a motion mask. They can
        // surround a newly drawn window, caret or opaque toolbar. Moving
        // a sparse set of them would drag old pixels into literal areas.
        if width < 64 || self.runs.len() < 3 * dy.unsigned_abs() {
            return None;
        }
        for (row, &(y, sy, x, len)) in self.runs.iter().enumerate() {
            if y != dst + row || sy != src + row || x != left || len != width {
                return None;
            }
        }
        Some(dy)
    }
}

#[derive(Default, Clone, Copy)]
pub(super) struct Predictor {
    last: Option<Instant>,
    delta: isize,
    area: (usize, usize, usize, usize),
    period: Duration,
    due: Option<Instant>,
    expiry: Option<Instant>,
    shown: bool,
}
impl Predictor {
    pub(super) fn record(&mut self, t: Instant, scroll: Scroll) {
        let Some(dy) = scroll.shift() else {
            *self = Self::default();
            return;
        };
        let gap = self
            .last
            .map(|prev| t.saturating_duration_since(prev))
            .unwrap_or_default();
        let (top, _, left, width) = scroll.runs[0];
        let area = (top, scroll.runs.len(), left, width);
        let valid = self.delta == dy
            && self.area == area
            && (Duration::from_millis(12)..=Duration::from_millis(42)).contains(&gap);
        let steady = valid && gap.abs_diff(self.period) <= gap / 4;
        *self = Self {
            last: Some(t),
            delta: dy,
            area,
            period: if valid { gap } else { Duration::ZERO },
            ..Self::default()
        };
        if steady {
            self.due = Some(t + (gap * 3 / 2).max(Duration::from_millis(23)));
            self.expiry = Some(t + (gap * 3).min(Duration::from_millis(78)));
        }
    }
    pub(super) fn wait(&self, t: Instant, limit: Duration, enabled: bool) -> Duration {
        let next = if self.shown {
            if !enabled {
                return Duration::ZERO;
            }
            self.expiry
        } else if enabled {
            self.due
        } else {
            None
        };
        next.map_or(limit, |by| limit.min(by.saturating_duration_since(t)))
    }
    // All the runs were validated as a single contiguous rectangle in shift().
    // Copy the output once, including the unmodified banner, sidebars and newly
    // exposed rows. The reference is immutable even if the estimate is cancelled.
    fn project(&self, base: &Base) -> Option<Frame> {
        let (top, rows, left, width) = self.area;
        let stride = base.w as usize;
        let distance = self.delta.unsigned_abs();
        if raw_len(base.w, base.h)? != base.pixels.len()
            || rows <= distance
            || left + width > stride
            || top + rows > base.h as usize
        {
            return None;
        }
        let start = if self.delta < 0 { top + distance } else { top };
        let mut out = Vec::with_capacity(base.pixels.len());
        let mut cursor = 0;
        for y in start..start + rows - distance {
            let target = 4 * (y * stride + left);
            let source = 4 * (y.checked_add_signed(self.delta)? * stride + left);
            out.extend_from_slice(&base.pixels[cursor..target]);
            out.extend_from_slice(&base.pixels[source..source + 4 * width]);
            cursor = target + 4 * width;
        }
        out.extend_from_slice(&base.pixels[cursor..]);
        Some(Frame {
            upload: Default::default(),
            width: base.w,
            height: base.h,
            codec: PREDICTED,
            key: true,
            data: Bytes::from(out),
        })
    }
}

impl Desktop {
    pub fn prediction(&self, enabled: bool) -> Option<Frame> {
        self.prediction_at(Instant::now(), enabled, Instant::now)
    }
    fn prediction_at(
        &self,
        t: Instant,
        enabled: bool,
        finish: impl FnOnce() -> Instant,
    ) -> Option<Frame> {
        let (base, plan, expiry) = {
            let mut rx = self.receive.lock().unwrap();
            let Receive {
                active, predictor, ..
            } = &mut *rx;
            let base = active.as_ref()?;
            let expiry = predictor.expiry?;
            if !enabled || t >= expiry {
                let restore = predictor.shown;
                *predictor = Predictor::default();
                return restore.then(|| Frame {
                    upload: Default::default(),
                    width: base.w,
                    height: base.h,
                    codec: RESTORE,
                    key: true,
                    data: base.pixels.clone(),
                });
            }
            if predictor.shown || t < predictor.due? {
                return None;
            }
            predictor.due = None;
            if t + Duration::from_millis(4) >= expiry {
                return None;
            }
            (base.clone(), *predictor, expiry)
        };
        // Do not block the arrival of a real frame during a full UHD copy.
        // A new base, a reset, or a missed deadline supersedes the result.
        let frame = plan.project(&base)?;
        let done = finish();
        let mut rx = self.receive.lock().unwrap();
        let latest = rx.active.as_ref()?;
        if done + Duration::from_millis(3) >= expiry
            || rx.predictor.expiry != Some(expiry)
            || base.id != latest.id
            || base.pixels.as_ptr() != latest.pixels.as_ptr()
        {
            return None;
        }
        rx.predictor.shown = true;
        Some(frame)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    impl Predictor {
        fn poll(&mut self, t: Instant, enabled: bool, base: &Base) -> Option<Frame> {
            let desktop = Desktop::default();
            {
                let mut rx = desktop.receive.lock().unwrap();
                rx.active = Some(base.clone());
                rx.predictor = *self;
            }
            let result = desktop.prediction_at(t, enabled, || t);
            *self = desktop.receive.into_inner().unwrap().predictor;
            result
        }
    }
    #[test]
    fn late_forecasts_or_new_frames_win_without_restoring_stale_pixels() {
        let t = Instant::now();
        let at = |ms| t + Duration::from_millis(ms);
        for mode in 0..3 {
            let desktop = Desktop::default();
            {
                let mut rx = desktop.receive.lock().unwrap();
                rx.active = Some(image());
                for ms in [0, 16, 32] {
                    rx.predictor.record(at(ms), motion());
                }
            }
            let result = desktop.prediction_at(at(59), true, || {
                // The decoder must be able to replace a frame during projection,
                // even when the new screen starts with the same reference id.
                let mut rx = desktop.receive.try_lock().unwrap();
                match mode {
                    0 => {
                        rx.active = Some(image());
                        at(62)
                    }
                    1 => {
                        rx.predictor = Predictor::default();
                        at(62)
                    }
                    _ => at(79),
                }
            });
            assert!(result.is_none());
            assert!(desktop.prediction_at(at(85), true, || at(85)).is_none());
        }
    }
    #[test]
    fn reverse_scroll_moves_only_inside_the_verified_rectangle() {
        let base = image();
        let t = Instant::now();
        let at = |ms| t + Duration::from_millis(ms);
        let mut p = Predictor::default();
        for ms in [0, 16, 32] {
            let mut m = Scroll::default();
            for y in 22..182 {
                m.push(y, y - 6, 16, 112);
            }
            p.record(at(ms), m);
        }
        let frame = p.poll(at(60), true, &base).unwrap();
        for row in 0..200 {
            for x in 0..160 {
                let source = if (28..182).contains(&row) && (16..128).contains(&x) {
                    row - 6
                } else {
                    row
                };
                assert_eq!(frame.data[(row * 160 + x) * 4], source as u8);
            }
        }
        assert_eq!(p.poll(at(65), false, &base).unwrap().codec, RESTORE);
    }
    fn image() -> Base {
        let mut data = Vec::new();
        for row in 0u8..200 {
            data.extend(vec![row; 160 * 4]);
        }
        Base {
            id: 7,
            w: 160,
            h: 200,
            pixels: Bytes::from(data),
        }
    }
    fn motion() -> Scroll {
        let mut s = Scroll::default();
        for y in 22..182 {
            s.runs.push((y, y + 6, 0, 128));
        }
        s
    }
    #[test]
    fn forecast_one_motion_step_then_restore_without_influencing_reference() {
        let base = image();
        let mut p = Predictor::default();
        let t = Instant::now();
        let at = |ms| t + Duration::from_millis(ms);
        for ms in [0, 16, 32] {
            p.record(at(ms), motion());
        }
        assert!(p.wait(at(32), Duration::from_millis(60), true) < Duration::from_millis(32));
        assert!(p.poll(at(55), true, &base).is_none());
        let b = p.poll(at(59), true, &base).unwrap();
        assert_eq!(b.codec, PREDICTED);
        assert_eq!(b.data[70 * 160 * 4], 76);
        assert_eq!(b.data[70 * 160 * 4 + 128 * 4], 70);
        assert_eq!(b.data[197 * 160 * 4], 197);
        assert!(p.poll(at(63), true, &base).is_none());
        let original = p.poll(at(84), true, &base).unwrap();
        assert_eq!(original.codec, RESTORE);
        assert_eq!(original.data, base.pixels);
        assert!(p.poll(at(155), true, &base).is_none());
    }
    #[test]
    fn uhd_forecast_preserves_sidebars_and_restores_the_exact_base() {
        for (w, h) in [(3840, 2160), (2160, 3840)] {
            let mut buf = vec![0; w * h * 4];
            for (y, row) in buf.chunks_exact_mut(w * 4).enumerate() {
                row.fill(y as u8);
            }
            let base = Base {
                id: 7,
                w: w as u32,
                h: h as u32,
                pixels: Bytes::from(buf),
            };
            let mut p = Predictor::default();
            let t = Instant::now();
            let at = |ms| t + Duration::from_millis(ms);
            for ms in [0, 16, 32] {
                p.record(at(ms), motion());
            }
            let next = p.poll(at(59), true, &base).unwrap();
            assert_eq!(next.codec, PREDICTED);
            assert_eq!(next.data.len(), w * h * 4);
            assert_eq!(next.data[70 * w * 4], 76);
            assert_eq!(next.data[(70 * w + 128) * 4], 70);
            assert_eq!(next.data[(181 * w) * 4], 181);
            assert_eq!(next.data[(h * w - 1) * 4], (h - 1) as u8);
            assert_eq!(base.pixels[70 * w * 4], 70);
            let original = p.poll(at(82), true, &base).unwrap();
            assert_eq!(original.codec, RESTORE);
            assert_eq!(original.data.as_ptr(), base.pixels.as_ptr());
        }
    }
    #[test]
    fn disjoint_regions_and_layout_changes_do_not_paint_a_fake_scroll() {
        let base = image();
        let t = Instant::now();
        for mode in 0..4 {
            let mut p = Predictor::default();
            for step in 0..3 {
                let mut m = motion();
                match mode {
                    0 => m.runs.retain(|(y, ..)| !(80..=110).contains(y)),
                    1 => m.runs[21].2 = 16,
                    2 => m.runs[21].3 = 64,
                    _ if step == 2 => {
                        for x in &mut m.runs {
                            x.2 = 16;
                        }
                    }
                    _ => (),
                }
                p.record(t + Duration::from_millis(16 * step), m);
            }
            assert!(
                p.poll(t + Duration::from_millis(59), true, &base).is_none(),
                "motion {mode}"
            );
        }
    }
    #[test]
    fn no_estimate_on_scene_change_or_game_mode_or_jitter() {
        let base = image();
        let t = Instant::now();
        let at = |ms| t + Duration::from_millis(ms);
        let mut p = Predictor::default();
        for ms in [0, 16, 32] {
            p.record(at(ms), motion());
        }
        assert!(p.poll(at(61), false, &base).is_none());
        assert!(p.poll(at(62), true, &base).is_none());
        for ms in [100, 116, 132] {
            p.record(at(ms), motion());
        }
        p.record(at(150), Scroll::default());
        assert!(p.poll(at(180), true, &base).is_none());
        for ms in [300, 341, 360] {
            p.record(at(ms), motion());
        }
        assert!(p.poll(at(390), true, &base).is_none());
    }
}
