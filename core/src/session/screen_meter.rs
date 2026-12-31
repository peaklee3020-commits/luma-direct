//! Native viewer telemetry. Aggregate counts and microseconds only. No frame
//! bytes, clipboard, key data or host identifiers are carried in this packet.
use super::*;
use bytes::BufMut;
use std::sync::Mutex;

#[derive(Default, Clone, Copy, Debug, PartialEq, Eq)]
struct Sample {
    shown: u32,
    generated: u32,
    decoded: u32,
    work_us: u32,
}
#[derive(Default)]
struct State {
    pending: Sample,
    published: Sample,
}
#[derive(Default)]
pub(super) struct ScreenMeter(Mutex<State>);
impl ScreenMeter {
    pub fn record(&self, kind: u32, micros: u32) {
        let p = &mut self.0.lock().unwrap().pending;
        match kind {
            1 => p.decoded = p.decoded.saturating_add(1),
            2 => {
                p.shown = p.shown.saturating_add(1);
                p.work_us = p.work_us.saturating_add(micros.min(10_000_000));
            }
            3 => p.generated = p.generated.saturating_add(1),
            _ => {}
        }
    }
    pub(super) fn publish(&self, elapsed: u32) -> Bytes {
        let ms = elapsed.max(1);
        let fps = |n: u32| ((n as u64 * 1000 + ms as u64 / 2) / ms as u64).min(1000) as u32;
        let mut lock = self.0.lock().unwrap();
        let p = std::mem::take(&mut lock.pending);
        let value = Sample {
            shown: fps(p.shown),
            generated: fps(p.generated),
            decoded: fps(p.decoded),
            work_us: p.work_us / p.shown.max(1),
        };
        lock.published = value;
        let mut b = packet(PRESENTATION, 16);
        for n in [value.shown, value.generated, value.decoded, value.work_us] {
            b.put_u32(n);
        }
        b.freeze()
    }
    pub(super) fn apply(&self, mut b: Bytes) -> Result<()> {
        ensure!(b.len() == 16, "帧统计包长度错误");
        let v = Sample {
            shown: b.get_u32(),
            generated: b.get_u32(),
            decoded: b.get_u32(),
            work_us: b.get_u32(),
        };
        ensure!(
            v.shown <= 1000 && v.generated <= 1000 && v.decoded <= 1000 && v.work_us <= 10_000_000,
            "帧统计超出范围"
        );
        self.0.lock().unwrap().published = v;
        Ok(())
    }
    pub fn reset(&self) {
        *self.0.lock().unwrap() = State::default();
    }
    pub fn add_to(&self, stats: &mut Stats) {
        let v = self.0.lock().unwrap().published;
        stats.viewer_fps = v.shown;
        stats.viewer_generated = v.generated;
        stats.viewer_decoded = v.decoded;
        stats.viewer_work_us = v.work_us;
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[tokio::test]
    async fn distinguish_real_frames_from_generated_and_do_not_count_idle_repaints() {
        let view = ScreenMeter::default();
        let host = ScreenMeter::default();
        for _ in 0..123 {
            view.record(1, 0);
        }
        for _ in 0..60 {
            view.record(2, 1200);
            view.record(2, 3800);
            view.record(3, 9000);
        }
        view.record(4, 500);
        let payload = view.publish(2000);
        assert!(read(&mut &payload[..], false).await.is_err());
        let (tag, b) = read(&mut &payload[..], true).await.unwrap();
        assert_eq!(tag, PRESENTATION);
        host.apply(b).unwrap();
        let mut s = Stats::default();
        host.add_to(&mut s);
        assert_eq!(
            (
                s.viewer_fps,
                s.viewer_generated,
                s.viewer_decoded,
                s.viewer_work_us
            ),
            (60, 30, 62, 2500)
        );
        let _ = view.publish(1000);
        view.add_to(&mut s);
        assert_eq!(
            (
                s.viewer_fps,
                s.viewer_generated,
                s.viewer_decoded,
                s.viewer_work_us
            ),
            (0, 0, 0, 0)
        );
        assert!(host.apply(Bytes::from_static(&[255; 16])).is_err());
        assert!(host.apply(Bytes::from_static(&[0; 15])).is_err());
    }
}
