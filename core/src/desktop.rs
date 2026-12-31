//! A lossless desktop snapshot on the background stream, followed by small
//! independent updates on the ordered video stream. The snapshot itself is
//! never presented. Each update specifies the complete difference from one
//! acknowledged snapshot. Verified scroll copies advance that snapshot on
//! the reliable ordered stream, before the native presentation queue. A new
//! transport always starts from a keyframe and discards both references.
mod dictionary;
mod predict;
mod repair;
mod upload;
use crate::palette::Palette;
use crate::still::raw_len;
use anyhow::{ensure, Result};
use bytes::{Buf, BufMut, Bytes};
use lz4_flex::block;
use predict::{Predictor, Scroll};
use std::{
    sync::{
        atomic::{AtomicBool, Ordering::Relaxed},
        Mutex,
    },
    time::{Duration, Instant},
};
use upload::next_snapshot;
pub use upload::Upload;

pub const RGB: u32 = 4;
// Wire only. After validation and decoding the native viewer receives an
// independent RGB picture, never a new opaque video codec.
pub const RGB_FIRST: u32 = 7;
// v6 lacks first-picture progress reports. A large v7 desktop can replace
// both a lossy keyframe and the subsequent full background photograph.
pub const V6_FIRST: usize = 512 * 1024;
pub const MAX_FIRST: usize = 3 * 1024 * 1024;
const MAX_PATCH: usize = 1024 * 1024;
const BLOCK: usize = 64 * 4;
const PROBE_X: usize = 24;
const PROBE_Y: usize = 16;
const MIN_REFRESH: Duration = Duration::from_millis(1400);
const ADVANCE: u32 = 1 << 31;
const RELATIVE: u32 = 1 << 30;
const ZSTD: u32 = 1 << 29;
const INDEXED: u32 = 1 << 28;
const DICTIONARY: u32 = 1 << 26;

#[derive(Clone, Copy)]
enum Encoding<'a> {
    Original,
    Compact,
    Indexed {
        dictionary: Option<&'a dictionary::Encoder>,
        sparse: bool,
    },
}

#[derive(Clone)]
pub struct Base {
    pub id: u32,
    pub w: u32,
    pub h: u32,
    pub pixels: Bytes,
}
impl Base {
    fn matches(&self, w: u32, h: u32) -> bool {
        (self.w, self.h) == (w, h)
    }
}

#[derive(Default)]
struct Capture {
    dictionary: Option<dictionary::Encoder>,
    repairs: repair::Repairs,
    signature: Vec<u32>,
    size: (u32, u32),
    samples: u8,
    quiet: u8,
    retry_motion: bool,
    serial: u32,
    last: Option<Instant>,
    offered: Option<Base>,
    ready: bool,
}
impl Capture {
    fn probe(&mut self, w: u32, h: u32, stride: usize, pixels: &[u8]) -> (usize, usize) {
        let row = w as usize * 4;
        // Reject animation covering a large part of the screen cheaply.
        // This is only a choice of codec. The actual encoder compares every byte.
        let mut count = 0;
        let mut changed = 0;
        for y in (0..h as usize).step_by(PROBE_Y) {
            for x in (0..row).step_by(PROBE_X * 4) {
                let i = y * stride + x;
                let sample = u32::from_ne_bytes(pixels[i..i + 4].try_into().unwrap());
                if let Some(old) = self.signature.get_mut(count) {
                    if *old != sample {
                        changed += 1;
                        *old = sample;
                    }
                } else {
                    self.signature.push(sample);
                    changed += 1;
                }
                count += 1;
            }
        }
        (changed, count)
    }
}
#[derive(Default)]
struct Receive {
    snapshot: u64,
    spare: Option<(Upload, Vec<u8>)>,
    dictionary: Option<std::sync::Arc<dictionary::Decoder>>,
    pending: Option<Base>,
    active: Option<Base>,
    predictor: Predictor,
}
#[derive(Default)]
pub struct Desktop {
    capture: Mutex<Capture>,
    receive: Mutex<Receive>,
    compact: AtomicBool,
    indexed: AtomicBool,
}

fn desktop_like(row: usize, h: u32, stride: usize, pixels: &[u8]) -> bool {
    // Avoid a full compression trial for photographs/video. This probe
    // can only select a codec. It is never used to infer output pixels.
    let mut varied = 0;
    let mut probes = 0;
    for line in pixels.chunks_exact(stride).take(h as usize).step_by(17) {
        for block in line[..row].as_chunks::<64>().0 {
            varied += usize::from(block[..60] != block[4..]);
            probes += 1;
        }
    }
    varied * 3 <= probes * 2
}

impl Desktop {
    pub fn set_compact(&self, enabled: bool) {
        self.compact.store(enabled, Relaxed);
    }
    pub fn compact(&self) -> bool {
        self.compact.load(Relaxed)
    }
    pub fn set_indexed(&self, enabled: bool) {
        self.indexed.store(enabled, Relaxed);
    }
    pub fn indexed(&self) -> bool {
        self.compact() && self.indexed.load(Relaxed)
    }
    // Only the first picture on a newly authenticated transport can use
    // this short path. Its successors share the same reliable video stream.
    pub fn first(
        &self,
        w: u32,
        h: u32,
        stride: usize,
        pixels: &[u8],
        budget: usize,
    ) -> Option<Vec<u8>> {
        let n = raw_len(w, h)?;
        let row = w as usize * 4;
        if !self.compact()
            || w.max(h) < 2560
            || stride < row
            || stride.checked_mul(h as usize)? > pixels.len()
        {
            return None;
        }
        if !desktop_like(row, h, stride, pixels) {
            return None;
        }
        let mut buf = Vec::with_capacity(n);
        for line in pixels.chunks_exact(stride).take(h as usize) {
            buf.extend_from_slice(&line[..row]);
        }
        let (compressed, limit) = if self.indexed() {
            (
                crate::still::tiles::encode(&buf, w, h, None).ok()?,
                budget.min(MAX_FIRST),
            )
        } else {
            (
                crate::still::pack_desktop(&buf, w).ok()?,
                budget.min(V6_FIRST),
            )
        };
        if compressed.len() + 4 > limit {
            return None;
        }
        let mut tx = self.capture.lock().unwrap();
        let id = tx.serial.wrapping_add(1).max(1);
        *tx = Capture {
            serial: id,
            size: (w, h),
            ready: true,
            samples: 1,
            offered: Some(Base {
                id,
                w,
                h,
                pixels: buf.into(),
            }),
            ..Default::default()
        };
        tx.probe(w, h, stride, pixels);
        let mut packet = Vec::with_capacity(compressed.len() + 4);
        packet.put_u32(id);
        packet.extend_from_slice(&compressed);
        Some(packet)
    }
    #[cfg(test)]
    pub fn decode_first(&self, w: u32, h: u32, packet: Bytes) -> Result<Bytes> {
        self.decode_key(w, h, packet, &mut Upload::default())
    }

    pub fn decode_key(
        &self,
        w: u32,
        h: u32,
        mut packet: Bytes,
        upload: &mut Upload,
    ) -> Result<Bytes> {
        ensure!(
            self.compact() && w.max(h) >= 2560 && (5..=MAX_FIRST).contains(&packet.len()),
            "原色首帧格式错误"
        );
        let id = packet.get_u32();
        ensure!(id != 0, "原色首帧编号错误");
        let pixels: Bytes = if self.indexed() {
            crate::still::tiles::decode(&packet, w, h, None)?
        } else {
            ensure!(packet.len() + 4 <= V6_FIRST, "原色首帧超出协商范围");
            crate::still::unpack_desktop(&packet, w, h)?
        }
        .into();
        *upload = Upload {
            current: next_snapshot(),
            ..Default::default()
        };
        *self.receive.lock().unwrap() = Receive {
            snapshot: upload.current,
            active: Some(Base {
                id,
                w,
                h,
                pixels: pixels.clone(),
            }),
            ..Default::default()
        };
        Ok(pixels)
    }
    pub fn reset(&self) {
        let mut tx = self.capture.lock().unwrap();
        *tx = Capture {
            serial: tx.serial,
            ..Default::default()
        };
        *self.receive.lock().unwrap() = Receive::default();
    }

    #[cfg(test)]
    fn prepare(
        &self,
        w: u32,
        h: u32,
        stride: usize,
        pixels: &[u8],
        budget: usize,
        offer: impl FnOnce(Base) -> bool,
    ) -> Option<Vec<u8>> {
        self.prepare_ordered(
            (w, h),
            stride,
            pixels,
            budget,
            |image, _| offer(image),
            || true,
        )
    }
    pub fn prepare_ordered(
        &self,
        (w, h): (u32, u32),
        stride: usize,
        pixels: &[u8],
        budget: usize,
        offer: impl FnOnce(Base, Option<Base>) -> bool,
        can_publish: impl FnOnce() -> bool,
    ) -> Option<Vec<u8>> {
        let n = raw_len(w, h)?;
        let compact = self.compact() && w.max(h) >= 2560;
        let indexed = compact && self.indexed();
        let row = w as usize * 4;
        if stride < row || stride.checked_mul(h as usize)? > pixels.len() {
            return None;
        }
        let mut tx = self.capture.lock().unwrap();
        if tx.size != (w, h) {
            tx.size = (w, h);
            tx.dictionary = None;
            tx.repairs = repair::Repairs::default();
            tx.quiet = 0;
            tx.samples = 0;
            tx.retry_motion = false;
            tx.offered = None;
            tx.ready = false;
            tx.last = None;
            tx.signature.clear();
        }
        let (changed, count) = tx.probe(w, h, stride, pixels);
        tx.samples = tx.samples.saturating_add(1);
        let active = changed * 12 > count;
        tx.quiet = if active {
            0
        } else {
            tx.quiet.saturating_add(1)
        };
        // A 4K BGRA anchor is 31.6 MiB. Reuse its allocation only when no
        // writer, acknowledged snapshot or other reader can still observe it.
        let snapshot = |id, old: Option<Base>| {
            let mut dst = old
                .and_then(|image| image.pixels.try_into_mut().ok())
                .unwrap_or_else(|| bytes::BytesMut::with_capacity(n));
            dst.clear();
            if row == stride {
                dst.extend_from_slice(&pixels[..n]);
            } else {
                for line in pixels.chunks_exact(stride).take(h as usize) {
                    dst.extend_from_slice(&line[..row]);
                }
            }
            Base {
                id,
                w,
                h,
                pixels: dst.freeze(),
            }
        };
        if tx.ready {
            if let Some(base) = tx.offered.clone() {
                // The signature describes the last probe, not necessarily
                // the last published frame. A rejected scroll may be
                // repeated unchanged while the old reference is still live.
                let retry = std::mem::take(&mut tx.retry_motion);
                let shift = if retry || changed * 120 > count {
                    translation(&base, pixels, stride, None, false)
                } else {
                    None
                };
                if !active || shift.is_some() {
                    let encoding = if indexed {
                        let dict = tx
                            .dictionary
                            .get_or_insert_with(|| dictionary::encoder(&base));
                        // A probe represents 24 x 16 pixels. Estimate eight
                        // bytes per changed pixel for BGRA plus run overhead.
                        // This only permits a retry, never a pixel copy.
                        Encoding::Indexed {
                            dictionary: Some(dict),
                            sparse: changed > 0 && changed * PROBE_X * PROBE_Y * 8 <= MAX_PATCH,
                        }
                    } else if compact {
                        Encoding::Compact
                    } else {
                        Encoding::Original
                    };
                    if let Some(mut packet) = encode(&base, pixels, stride, budget, shift, encoding)
                    {
                        // A new dialog or paragraph must not be sent again on
                        // every blink of the caret. Keep tiny edits independent.
                        if indexed && packet.len() > 1536 {
                            packet[4] |= 0x80;
                        }
                        // Compute while a previous hardware encode completes.
                        // No delta state can advance until that picture is in
                        // the ordered stream. A busy encoder keeps the prior
                        // reference and can fall back to a video frame.
                        if !can_publish() {
                            tx.retry_motion = shift.is_some();
                            return None;
                        }
                        if packet[4] & 0x80 != 0 {
                            let id = base.id.wrapping_add(1).max(1);
                            drop(base);
                            let previous = tx.offered.take();
                            tx.offered = Some(snapshot(id, previous));
                            tx.serial = id;
                        }
                        return Some(packet);
                    }
                }
                let now = Instant::now();
                if indexed
                    && tx.repairs.allowed(now, budget, shift.is_some())
                    && desktop_like(row, h, stride, pixels)
                    && can_publish()
                {
                    let id = base.id.wrapping_add(1).max(1);
                    let image = snapshot(id, None);
                    if let Some(packet) = tx.repairs.try_packet(now, &base, &image, shift) {
                        tx.dictionary = None;
                        tx.offered = Some(image);
                        tx.serial = id;
                        return Some(packet);
                    }
                }
            }
        }
        // The first video picture can take an RTT or longer to drain.
        // Start a paced, background v6 reference on the first available
        // scan so it can already be in flight while that picture decodes.
        // Don't cancel an in-flight, paced reference before the receiver
        // has had time to receive, decompress and acknowledge it.
        let refresh = if compact && !tx.ready && tx.offered.is_some() {
            Duration::from_secs(18)
        } else {
            MIN_REFRESH
        };
        if (!compact && tx.samples < 3)
            || (tx.last.is_some() && tx.quiet < 2)
            || tx.last.is_some_and(|t| t.elapsed() < refresh)
        {
            return None;
        }
        tx.serial = tx.serial.wrapping_add(1).max(1);
        let base = snapshot(tx.serial, None);
        tx.last = Some(Instant::now());
        let prior = if indexed && tx.ready {
            tx.offered.clone()
        } else {
            None
        };
        if offer(base.clone(), prior) {
            tx.dictionary = None;
            tx.offered = Some(base);
            tx.ready = false;
        }
        None
    }
    pub fn confirm(&self, id: u32) {
        let mut tx = self.capture.lock().unwrap();
        if tx.offered.as_ref().is_some_and(|b| b.id == id) {
            tx.ready = true;
            // The visible pane may have moved while the anchor was in
            // flight, even if the two most recent probes were identical.
            tx.retry_motion = true;
        }
    }
    pub fn reject(&self, id: u32) {
        let mut tx = self.capture.lock().unwrap();
        if !tx.ready && tx.offered.as_ref().is_some_and(|b| b.id == id) {
            tx.offered = None;
            tx.last = Some(Instant::now());
        }
    }
    pub fn current(&self, id: u32) -> bool {
        self.capture
            .lock()
            .unwrap()
            .offered
            .as_ref()
            .is_some_and(|b| b.id == id)
    }
    pub fn store(&self, base: Base) {
        self.receive.lock().unwrap().pending = Some(base);
    }
    pub fn reference(&self, id: u32, w: u32, h: u32) -> Option<Base> {
        let rx = self.receive.lock().unwrap();
        rx.pending
            .iter()
            .chain(rx.active.iter())
            .find(|b| b.id == id && b.matches(w, h))
            .cloned()
    }
    pub fn cancel_prediction(&self) {
        self.receive.lock().unwrap().predictor = Predictor::default();
    }
    pub fn wait(&self, limit: Duration, enabled: bool) -> Duration {
        self.receive
            .lock()
            .unwrap()
            .predictor
            .wait(Instant::now(), limit, enabled)
    }
    #[cfg(test)]
    pub fn decode(&self, w: u32, h: u32, packet: Bytes) -> Result<Option<Bytes>> {
        self.decode_update(w, h, packet, &mut Upload::default())
    }

    pub fn decode_update(
        &self,
        w: u32,
        h: u32,
        mut packet: Bytes,
        upload: &mut Upload,
    ) -> Result<Option<Bytes>> {
        *upload = Upload::default();
        ensure!(
            packet.len() >= 8 && packet.len() <= MAX_PATCH + 8,
            "原色增量包长度错误"
        );
        let id = packet.get_u32();
        let field = packet.get_u32();
        let advance = field & ADVANCE != 0;
        let relative = field & RELATIVE != 0;
        let zstd = field & ZSTD != 0;
        let indexed = field & INDEXED != 0;
        let tiled = field == repair::FLAG;
        let uses_dictionary = field & DICTIONARY != 0;
        let n = if tiled {
            ensure!(
                self.indexed() && w.max(h) >= 2560 && packet.len() + 8 <= repair::MAX_BYTES,
                "原色刷新参数错误"
            );
            0
        } else {
            (field & !(ADVANCE | RELATIVE | ZSTD | INDEXED | DICTIONARY)) as usize
        };
        ensure!(!uses_dictionary || indexed, "原色字典格式错误");
        ensure!(!indexed || (zstd && self.indexed()), "未协商原色索引");
        ensure!(!zstd || relative, "原色增量压缩格式错误");
        ensure!(
            !relative || (n != 0 && self.compact() && w.max(h) >= 2560),
            "原色增量格式未协商"
        );
        let frame_bytes = raw_len(w, h);
        ensure!(
            id != 0 && n <= MAX_PATCH && frame_bytes.is_some(),
            "原色增量参数错误"
        );
        let (base, dictionary, snapshot, spare) = {
            let mut rx = self.receive.lock().unwrap();
            if rx.pending.as_ref().is_some_and(|b| b.id == id) {
                rx.active = rx.pending.take();
                rx.snapshot = next_snapshot();
                rx.dictionary = None;
                rx.predictor = Predictor::default();
            }
            let Some(base) = &rx.active else {
                return Ok(None);
            };
            if base.id != id || !base.matches(w, h) {
                return Ok(None);
            }
            ensure!(Some(base.pixels.len()) == frame_bytes, "原色参考帧长度错误");
            let base = base.clone();
            // Even if the first advance only moved rows, pin its *old*
            // reference for the first indexed packet that follows it.
            if !tiled
                && (advance || uses_dictionary)
                && w.max(h) >= 2560
                && self.indexed()
                && rx.dictionary.is_none()
            {
                rx.dictionary = Some(std::sync::Arc::new(dictionary::decoder(&base)));
            }
            let spare = if n != 0 && !tiled {
                rx.spare.take()
            } else {
                None
            };
            (base, rx.dictionary.clone(), rx.snapshot, spare)
        };
        if tiled {
            let dict = zstd::dict::DecoderDictionary::copy(&crate::still::tiles::samples(&base));
            let data = crate::still::tiles::decode_using(&packet, w, h, Some(&base), Some(&dict))?;
            let pixels = Bytes::from(data);
            let mut rx = self.receive.lock().unwrap();
            rx.dictionary = None;
            rx.predictor = Predictor::default();
            rx.snapshot = next_snapshot();
            upload.current = rx.snapshot;
            rx.active = Some(Base {
                id: id.wrapping_add(1).max(1),
                w,
                h,
                pixels: pixels.clone(),
            });
            return Ok(Some(pixels));
        }
        let mut area = Upload {
            base: snapshot,
            current: snapshot,
            ..Default::default()
        };
        if n == 0 {
            ensure!(!advance && packet.is_empty(), "空增量包含额外内容");
            self.cancel_prediction();
            *upload = area;
            return Ok(Some(base.pixels));
        }
        let data = if uses_dictionary {
            ensure!(dictionary.is_some(), "原色字典不可用");
            crate::still::decompress_using(&packet, n, dictionary.as_deref())?
        } else if zstd {
            crate::still::decompress(&packet, n)?
        } else {
            block::decompress(&packet, n)?
        };
        ensure!(data.len() == n, "原色增量长度错误");
        let mut patch = &data[..];
        let mut palette = indexed.then(Palette::default);
        let mut expanded = 0;
        // Ordered, disjoint runs let us write each output byte once. Even
        // overlapping scrolls always read from the immutable prior frame.
        let mut dst = upload::surface(spare, &base, snapshot);
        let filled = !dst.is_empty();
        let mut end = 0;
        let mut scroll = Scroll::default();
        let mut previous_y = 0;
        while !patch.is_empty() {
            ensure!(patch.len() >= 6, "原色增量头部不完整");
            let field = patch.get_u16();
            let copy = field & 0x8000 != 0;
            let y = (field & 0x7fff) as usize + previous_y;
            if relative {
                previous_y = y;
            }
            let x = patch.get_u16() as usize;
            let size = patch.get_u16() as usize;
            let pos = 4 * (y * w as usize + x);
            expanded += 6 + if copy { 2 } else { size * 4 };
            ensure!(
                size > 0
                    && pos >= end
                    && y < h as usize
                    && x + size <= w as usize
                    && expanded <= MAX_PATCH
                    && patch.len()
                        >= if copy {
                            2
                        } else if indexed {
                            size
                        } else {
                            size * 4
                        },
                "原色增量越界"
            );
            area.span(x, y, size);
            if !filled {
                dst.extend_from_slice(&base.pixels[end..pos]);
            }
            end = pos + size * 4;
            if !copy {
                if let Some(colors) = &mut palette {
                    if !filled {
                        dst.resize(end, 0);
                    }
                    colors.read(&mut patch, &mut dst[pos..end])?;
                    continue;
                }
            }
            let pixels = if copy {
                let sy = patch.get_u16().wrapping_add(previous_y as u16) as usize;
                ensure!(advance && sy < h as usize, "滚动增量源行越界");
                scroll.push(y, sy, x, size);
                let src = 4 * (sy * w as usize + x);
                &base.pixels[src..src + size * 4]
            } else {
                let (pixels, rest) = patch.split_at(size * 4);
                patch = rest;
                pixels
            };
            if filled {
                dst[pos..end].copy_from_slice(pixels);
            } else {
                dst.extend_from_slice(pixels);
            }
        }
        if !filled {
            dst.extend_from_slice(&base.pixels[end..]);
        }
        let result = Bytes::from(dst);
        if advance {
            let mut rx = self.receive.lock().unwrap();
            rx.predictor.record(Instant::now(), scroll);
            rx.snapshot = next_snapshot();
            area.current = rx.snapshot;
            rx.active = Some(Base {
                id: id.wrapping_add(1).max(1),
                w,
                h,
                pixels: result.clone(),
            });
        } else {
            self.cancel_prediction();
        }
        *upload = area;
        Ok(Some(result))
    }
}

// Sparse 32-byte probes vote for a vertical translation. A vote is never
// used as evidence of pixel equality. Every copied range is compared again.
fn translation(
    base: &Base,
    pixels: &[u8],
    stride: usize,
    ignore: Option<isize>,
    dense: bool,
) -> Option<isize> {
    let (row, h) = (base.w as usize * 4, base.h as usize);
    if h < 64 || row < 128 {
        return None;
    }
    let mut votes = vec![0u16; h * 2];
    let mut probes = 0;
    let mut heads = [usize::MAX; 4096];
    let mut older = vec![usize::MAX; h];
    let hash = |b: &[u8]| {
        let mut acc = 0u64;
        for v in b.as_chunks::<8>().0 {
            acc = (acc.rotate_left(13) ^ u64::from_ne_bytes(*v)).wrapping_mul(0x9e3779b97f4a7c15);
        }
        (acc >> 52) as usize
    };
    for i in 1..=11 {
        let x = ((row - 32) * i / 12) & !3;
        heads.fill(usize::MAX);
        for (y, prev) in older.iter_mut().enumerate() {
            let a = y * row + x;
            let key = hash(&base.pixels[a..a + 32]);
            *prev = std::mem::replace(&mut heads[key], y);
        }
        // Newly revealed text can be just a few pixels tall. Sample more
        // rows on the optional second pass, after excluding the main pane.
        let step = if dense { 1 } else { 11 };
        for y in (i % step..h).step_by(step) {
            let a = y * stride + x;
            let b = y * row + x;
            let probe = &pixels[a..a + 32];
            if probe[..28] == probe[4..] || probe == &base.pixels[b..b + 32] {
                continue;
            }
            // On a second pass let the remaining changed regions vote,
            // without counting repeated glyphs from the dominant pane.
            if let Some(sy) = ignore
                .and_then(|d| y.checked_add_signed(d))
                .filter(|&sy| sy < h)
            {
                let p = sy * row + x;
                if probe == &base.pixels[p..p + 32] {
                    continue;
                }
            }
            probes += 1;
            let mut sy = heads[hash(probe)];
            for _ in 0..48 {
                if sy == usize::MAX {
                    break;
                }
                let p = sy * row + x;
                if probe == &base.pixels[p..p + 32] {
                    votes[h + sy - y] += 1;
                }
                sy = older[sy];
            }
        }
    }
    let (at, &count) = votes.iter().enumerate().max_by_key(|(_, v)| *v)?;
    let min_votes = if dense { 2 } else { 5 };
    (count >= min_votes && count as usize * 10 >= probes).then_some(at as isize - h as isize)
}

fn encode(
    base: &Base,
    pixels: &[u8],
    stride: usize,
    budget: usize,
    shift: Option<isize>,
    encoding: Encoding<'_>,
) -> Option<Vec<u8>> {
    let compact = !matches!(encoding, Encoding::Original);
    let first = encode_rows(base, pixels, stride, budget, [shift, None], encoding);
    if shift.is_none() || first.as_ref().is_some_and(|p| !compact || p.len() <= 4096) {
        return first;
    }
    // Reuse rows from a second region only when it saves bytes. This also
    // keeps medium-sized glyph updates from filling a slow link in bursts.
    let limit = first.as_ref().map_or(budget, |p| p.len() - 1);
    translation(base, pixels, stride, shift, compact)
        .and_then(|other| encode_rows(base, pixels, stride, limit, [shift, Some(other)], encoding))
        .or(first)
}

// A window or a pane divider rarely starts at a multiple of 64 pixels.
// A mixed block may still consist entirely of two exact runs. Identify
// their shared boundary to the pixel, without ever inferring pixel values
// from the sparse motion probes. Unmatched blocks stay literal.
fn split_edge(
    line: &[u8],
    reference: &[u8],
    shifted: [Option<&[u8]>; 2],
) -> Option<(usize, u8, u8)> {
    if line.len() < 8 || shifted.iter().all(Option::is_none) {
        return None;
    }
    let candidates = [(Some(reference), 0), (shifted[0], 2), (shifted[1], 3)];
    for (src, first) in candidates {
        let Some(left) = src else { continue };
        if line[..4] != left[..4] {
            continue;
        }
        let cut = line
            .as_chunks::<4>()
            .0
            .iter()
            .zip(left.as_chunks::<4>().0)
            .position(|(a, b)| a != b)?
            * 4;
        for (src, second) in candidates {
            if first != second && src.is_some_and(|right| line[cut..] == right[cut..]) {
                return Some((cut, first, second));
            }
        }
    }
    None
}

fn row_commands<const CHUNK: usize>(
    base: &Base,
    pixels: &[u8],
    stride: usize,
    shifts: [Option<isize>; 2],
    compact: bool,
) -> Option<(Vec<u8>, bool)> {
    let mut diff = Vec::new();
    let row = base.w as usize * 4;
    let mut moved = false;
    let mut previous_y = 0;
    // Adjacent rows usually belong to the same scrolling pane. Learn the
    // span of its copies from earlier rows in this picture. It is a hint
    // only, and is never carried across frames or displays.
    let mut band = (row, 0);
    for (y, (reference, line)) in base
        .pixels
        .chunks_exact(row)
        .zip(pixels.chunks_exact(stride))
        .enumerate()
    {
        let line = &line[..row];
        if line == reference {
            continue;
        }
        let from = shifts.map(|d| {
            d.and_then(|dy| y.checked_add_signed(dy))
                .filter(|&sy| sy < base.h as usize)
        });
        let shifted = from.map(|src| src.map(|sy| &base.pixels[sy * row..(sy + 1) * row]));
        let mut start = 0;
        let mut kind = 0;
        let mut extent = (row, 0);
        let mut write = |a: usize, b: usize, op: u8| -> Option<()> {
            if op == 0 {
                return Some(());
            }
            if diff.len() + 6 + if op == 1 { b - a } else { 2 } > MAX_PATCH {
                return None;
            }
            // In v6 a steady scroll has a constant row step and source
            // offset. Compress those instead of two changing coordinates.
            diff.put_u16((y - previous_y) as u16 | if op >= 2 { 0x8000 } else { 0 });
            if compact {
                previous_y = y;
            }
            diff.put_u16((a / 4) as u16);
            diff.put_u16(((b - a) / 4) as u16);
            if op >= 2 {
                if compact && op == 2 {
                    extent = (extent.0.min(a), extent.1.max(b));
                }
                let sy = from[(op - 2) as usize]? as u16;
                diff.put_u16(sy.wrapping_sub(previous_y as u16));
                moved = true;
            } else {
                diff.extend_from_slice(&line[a..b]);
            }
            Some(())
        };
        // Merge whitespace into the copy only if both fixed margins AND
        // the whole moved span match. A caret, a changed edge or a second
        // scrolling pane can still use the exact per-block fallback.
        if compact {
            let (left, right) = band;
            if left < right
                && shifted[0].is_some_and(|src| {
                    line[..left] == reference[..left]
                        && line[right..] == reference[right..]
                        && line[left..right] == src[left..right]
                })
            {
                write(left, right, 2)?;
                continue;
            }
            if let Some(index) = shifted.iter().position(|r| *r == Some(line)) {
                write(0, row, 2 + index as u8)?;
                continue;
            }
        }
        let mut run = |i, op| {
            if op != kind {
                write(start, i, kind)?;
                start = i;
                kind = op;
            }
            Some(())
        };
        for i in (0..row).step_by(CHUNK) {
            let end = (i + CHUNK).min(row);
            let op = if reference[i..end] == line[i..end] {
                0
            } else if shifted[0].is_some_and(|r| r[i..end] == line[i..end]) {
                2
            } else if shifted[1].is_some_and(|r| r[i..end] == line[i..end]) {
                3
            } else {
                1
            };
            if op == 1 {
                if let Some((cut, first, second)) = split_edge(
                    &line[i..end],
                    &reference[i..end],
                    shifted.map(|candidate| candidate.map(|r| &r[i..end])),
                ) {
                    run(i, first)?;
                    run(i + cut, second)?;
                    continue;
                }
            }
            run(i, op)?;
        }
        write(start, row, kind)?;
        if extent.0 < extent.1 {
            band = (band.0.min(extent.0), band.1.max(extent.1));
        }
    }
    Some((diff, moved))
}

fn encode_rows(
    base: &Base,
    pixels: &[u8],
    stride: usize,
    budget: usize,
    shifts: [Option<isize>; 2],
    encoding: Encoding<'_>,
) -> Option<Vec<u8>> {
    let compact = !matches!(encoding, Encoding::Original);
    let (diff, moved) =
        row_commands::<BLOCK>(base, pixels, stride, shifts, compact).or_else(|| {
            // Dragged text can touch almost every 64-pixel block while changing
            // only a few pixels in each. On raw overflow, try finer runs once
            // before resorting to a repaint. Never recompress a packet that
            // missed the wire budget or retry the second motion search.
            if shifts[1].is_none()
                && matches!(encoding, Encoding::Indexed { sparse: true, .. })
                && budget >= 32 * 1024
            {
                row_commands::<{ 8 * 4 }>(base, pixels, stride, shifts, true)
            } else {
                None
            }
        })?;
    let mut flags = if moved { ADVANCE } else { 0 };
    let mut packed = if diff.is_empty() {
        Vec::new()
    } else {
        block::compress(&diff)
    };
    if compact && !diff.is_empty() {
        flags |= RELATIVE;
        if packed.len() > 2048 {
            if let Ok(smaller) = zstd::bulk::compress(&diff, 3) {
                if smaller.len() < packed.len() {
                    packed = smaller;
                    flags |= ZSTD;
                }
            }
        }
        if let Encoding::Indexed { dictionary, .. } = encoding {
            if packed.len() > 2048 {
                if let Some((size, smaller)) =
                    indexed_rows(&diff, dictionary).filter(|(_, b)| b.len() < packed.len())
                {
                    flags |= ZSTD | INDEXED;
                    if dictionary.is_some() {
                        flags |= DICTIONARY;
                    }
                    return packet_bytes(base.id, size, flags, smaller, budget);
                }
            }
        }
    }
    packet_bytes(base.id, diff.len(), flags, packed, budget)
}

// The row commands stay in order. Index only literal BGRA spans, leaving the
// verified copy positions intact. Photo-like patches can use the plain path.
fn indexed_rows(
    mut diff: &[u8],
    dictionary: Option<&dictionary::Encoder>,
) -> Option<(usize, Vec<u8>)> {
    let mut colors = Palette::default();
    let mut out = Vec::with_capacity(diff.len() / 2);
    let limit = diff.len();
    while !diff.is_empty() {
        let copy = diff[0] & 0x80 != 0;
        let n = u16::from_be_bytes([diff[4], diff[5]]) as usize * 4;
        let header = if copy { 8 } else { 6 };
        out.extend_from_slice(&diff[..header]);
        diff.advance(header);
        if !copy {
            colors.write(&diff[..n], &mut out);
            diff.advance(n);
        }
        if out.len() >= limit {
            return None;
        }
    }
    let compressed = if let Some(dict) = dictionary {
        zstd::bulk::Compressor::with_prepared_dictionary(dict)
            .ok()?
            .compress(&out)
            .ok()?
    } else {
        zstd::bulk::compress(&out, 3).ok()?
    };
    Some((out.len(), compressed))
}

fn packet_bytes(
    id: u32,
    size: usize,
    flags: u32,
    packed: Vec<u8>,
    budget: usize,
) -> Option<Vec<u8>> {
    if packed.len() + 8 > budget.min(MAX_PATCH) {
        return None;
    }
    let mut data = Vec::with_capacity(8 + packed.len());
    data.put_u32(id);
    data.put_u32(size as u32 | flags);
    data.extend_from_slice(&packed);
    Some(data)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn packet(id: u32, advance: bool, patch: &[u8]) -> Bytes {
        let mut data = Vec::new();
        data.put_u32(id);
        data.put_u32(patch.len() as u32 | (u32::from(advance) << 31));
        if !patch.is_empty() {
            data.extend(block::compress(patch));
        }
        Bytes::from(data)
    }

    #[test]
    fn returned_surface_can_be_reused_without_exposing_prior_caret_or_stale_rows() {
        let desk = Desktop::default();
        let base = |color| Base {
            id: 7,
            w: 2560,
            h: 32,
            pixels: Bytes::from(vec![color; 2560 * 32 * 4]),
        };
        let apply = |line: u8, advance: bool| {
            let mut area = Upload::default();
            let bytes = desk
                .decode_update(
                    2560,
                    32,
                    packet(7, advance, &[0, line, 0, 2, 0, 1, 1, 2, 3, 4]),
                    &mut area,
                )
                .unwrap()
                .unwrap();
            (bytes, area)
        };
        desk.store(base(77));
        let (a, area) = apply(1, false);
        let storage = a.as_ptr();
        desk.recycle(a.clone(), area);
        assert!(desk.receive.lock().unwrap().spare.is_none());
        desk.recycle(a, area);
        let (b, next) = apply(5, false);
        assert_eq!(b.as_ptr(), storage);
        let mut expected = vec![77; 2560 * 32 * 4];
        let pos = (2560 * 5 + 2) * 4;
        expected[pos..pos + 4].copy_from_slice(&[1, 2, 3, 4]);
        assert_eq!(&b[..], expected);
        desk.recycle(b, next);
        desk.store(base(19));
        let (c, changed) = apply(15, true);
        assert_ne!(area.current, changed.current);
        assert_eq!(c.as_ptr(), storage);
        expected.fill(19);
        let pos = (2560 * 15 + 2) * 4;
        expected[pos..pos + 4].copy_from_slice(&[1, 2, 3, 4]);
        assert_eq!(&c[..], expected);
        desk.recycle(c, changed);
        assert!(desk.receive.lock().unwrap().spare.is_none());
        assert_eq!(desk.reference(8, 2560, 32).unwrap().pixels, expected);
    }

    #[test]
    fn upload_bounds_follow_local_snapshots_not_peer_frame_numbers() {
        let desk = Desktop::default();
        let base = || Base {
            id: 7,
            w: 32,
            h: 24,
            pixels: Bytes::from(vec![0; 32 * 24 * 4]),
        };
        let update = |id, advance, bytes: &[u8]| {
            let mut area = Upload::default();
            let data = desk
                .decode_update(32, 24, packet(id, advance, bytes), &mut area)
                .unwrap()
                .unwrap();
            assert_eq!(data.len(), 32 * 24 * 4);
            area
        };
        desk.store(base());
        let plain = update(7, false, &[]);
        assert_ne!(plain.base, 0);
        assert_eq!(plain.base, plain.current);
        assert_eq!(plain.right, 0);
        let change = update(
            7,
            false,
            &[
                0, 3, 0, 11, 0, 1, 55, 22, 44, 255, 0, 10, 0, 2, 0, 1, 1, 2, 3, 255,
            ],
        );
        assert_eq!(
            (change.left, change.top, change.right, change.bottom),
            (2, 3, 12, 11)
        );
        assert_eq!(change.current, plain.base);
        assert_eq!(update(7, false, &[]), plain);
        let scroll = update(7, true, &[128, 1, 0, 2, 0, 5, 0, 3]);
        assert_eq!(
            (scroll.left, scroll.top, scroll.right, scroll.bottom),
            (2, 1, 7, 2)
        );
        assert_eq!(scroll.base, change.current);
        assert_ne!(scroll.current, scroll.base);
        assert_eq!(update(8, false, &[]).base, scroll.current);
        desk.reset();
        desk.store(base());
        let replacement = update(7, false, &[]);
        assert_ne!(replacement.base, plain.base);
        assert_ne!(replacement.base, scroll.current);
    }

    #[test]
    fn large_scroll_reads_the_original_rows_and_preserves_unpatched_pixels() {
        for (w, h) in [(2560usize, 1440usize), (3840, 2160)] {
            let desk = Desktop::default();
            let row = w * 4;
            let middle = row / 2;
            let mut image = vec![0; row * h];
            let mut patch = Vec::new();
            for (y, line) in image.chunks_exact_mut(row).enumerate() {
                line.fill(y as u8);
                line[..4].fill(0xfa);
                line[row - 4..].fill(0xfb);
                if y == 0 || y == h - 1 {
                    continue;
                }
                // Scroll the two panes in opposite directions. A literal
                // between them touches both ranges without overlapping.
                let left = [0x8000 | y, 1, w / 2 - 1, y + 1];
                let literal = [y, w / 2, 1, 0x1234, 0x5678];
                let right = [0x8000 | y, w / 2 + 1, w / 2 - 2, y - 1];
                for field in left.into_iter().chain(literal).chain(right) {
                    patch.put_u16(field as u16);
                }
            }
            let image = Bytes::from(image);
            let (w, h) = (w as u32, h as u32);
            desk.store(Base {
                id: u32::MAX,
                w,
                h,
                pixels: image.clone(),
            });
            let result = desk
                .decode(w, h, packet(u32::MAX, true, &patch))
                .unwrap()
                .unwrap();
            assert_eq!(result.len(), image.len());
            for (y, line) in result.chunks_exact(row).enumerate() {
                let at = y * row;
                if y == 0 || y + 1 == h as usize {
                    assert!(line == &image[at..at + row]);
                    continue;
                }
                assert_eq!(&line[..4], &[0xfa; 4]);
                assert!(line[4..middle] == image[at + row + 4..at + row + middle]);
                assert_eq!(&line[middle..middle + 4], &[0x12, 0x34, 0x56, 0x78]);
                assert!(line[middle + 4..row - 4] == image[at - row + middle + 4..at - 4]);
                assert_eq!(&line[row - 4..], &[0xfb; 4]);
            }
            // A zero-length update must reuse the newly advanced reference.
            let repeat = desk.decode(w, h, packet(1, false, &[])).unwrap().unwrap();
            assert_eq!(repeat.as_ptr(), result.as_ptr());
        }
    }

    #[test]
    fn malformed_scroll_never_advances_or_exposes_a_partial_reference() {
        let desk = Desktop::default();
        let mut image = vec![42; 1024];
        image[3 * 64..4 * 64].fill(93);
        let active = Base {
            id: 1,
            w: 16,
            h: 16,
            pixels: Bytes::from(image),
        };
        desk.store(active.clone());
        for second in [
            [0x8002, 7, 1, 0],  // overlaps the first range
            [0x8001, 0, 1, 0],  // out of order
            [0x8002, 8, 1, 16], // invalid source
            [0x8002, 8, 9, 4],  // extends beyond the row
        ] {
            let mut patch = Vec::new();
            for field in [0x8002, 0, 8, 3].into_iter().chain(second) {
                patch.put_u16(field);
            }
            assert!(desk.decode(16, 16, packet(1, true, &patch)).is_err());
            let result = desk.decode(16, 16, packet(1, false, &[])).unwrap().unwrap();
            assert_eq!(result, active.pixels);
        }
        for len in [1023, 1025] {
            desk.store(Base {
                pixels: Bytes::from(vec![0; len]),
                ..active.clone()
            });
            assert!(desk.decode(16, 16, packet(1, false, &[])).is_err());
        }
    }

    #[test]
    fn changes_restore_bytes_across_skips_padding_and_new_reference() {
        let desk = Desktop::default();
        let mut src = vec![32u8; 288 * 4 * 32];
        let mut offer = None;
        let mut prepare = |src: &[u8]| {
            desk.prepare(258, 32, 288 * 4, src, 8192, |b| {
                offer = Some(b);
                true
            })
        };
        for _ in 0..3 {
            assert!(prepare(&src).is_none());
        }
        let first = offer.unwrap();
        desk.store(first.clone());
        desk.confirm(first.id + 1);
        assert!(desk
            .prepare(258, 32, 288 * 4, &src, 8192, |_| false)
            .is_none());
        desk.confirm(first.id);
        let packet =
            |s: &[u8]| Bytes::from(desk.prepare(258, 32, 288 * 4, s, 8192, |_| false).unwrap());
        let empty = packet(&src);
        assert_eq!(empty.len(), 8);
        assert_eq!(
            desk.decode(258, 32, empty.clone())
                .unwrap()
                .unwrap()
                .as_ref(),
            first.pixels.as_ref()
        );
        src[4 * 11] = 19;
        let _lost = packet(&src);
        src[4 * 11] = 32;
        src[4 * 2] = 17;
        src[4 * (31 * 288 + 257)] = 18;
        let patch = packet(&src);
        desk.store(Base {
            id: 99,
            ..first.clone()
        });
        let result = desk.decode(258, 32, patch.clone()).unwrap().unwrap();
        let expected: Vec<u8> = src
            .chunks(288 * 4)
            .flat_map(|r| &r[..258 * 4])
            .copied()
            .collect();
        assert_eq!(result.as_ref(), expected);
        assert!(desk.decode(256, 32, patch.clone()).unwrap().is_none());
        desk.reset();
        assert!(desk.decode(258, 32, patch).unwrap().is_none());
    }
    #[test]
    fn scroll_at_unaligned_window_edges_stays_exact_at_2k_and_4k() {
        for (w, h) in [(2560usize, 1440usize), (3840, 2160)] {
            let tx = Desktop::default();
            let rx = Desktop::default();
            let row = w * 4;
            let stride = row + 128;
            let mut seed = 982781u32;
            let original: Vec<_> = (0..stride * h)
                .map(|_| {
                    seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                    (seed >> 24) as u8
                })
                .collect();
            let prepare = |pixels: &[u8]| {
                tx.prepare(w as u32, h as u32, stride, pixels, 64 * 1024, |b| {
                    rx.store(b);
                    true
                })
            };
            for _ in 0..3 {
                assert!(prepare(&original).is_none());
            }
            tx.confirm(1);
            let mut page = original.clone();
            let mut previous = original;
            let mut saved = None;
            for (step, panes) in [(4, 1), (-3, 2), (3, 1), (-4, 2)] {
                for y in 23..h - 23 {
                    // None of these edges are aligned to a 64-pixel block.
                    let left = 4 * 269;
                    let middle = if panes == 1 {
                        row - 4 * 109
                    } else {
                        4 * (w / 2 + 27)
                    };
                    let right = row - 4 * 109;
                    for (range, dy) in [(left..middle, step), (middle..right, -step)] {
                        let sy = y.checked_add_signed(dy).unwrap();
                        page[y * stride..][range.clone()]
                            .copy_from_slice(&previous[sy * stride..][range]);
                    }
                    page[y * stride + row..(y + 1) * stride].fill(0xaa);
                }
                // A real edit at a boundary must survive the split.
                page[405 * stride + 4 * 269] ^= 193;
                let packet = prepare(&page).expect("non-aligned scroll exceeded 64 KiB");
                assert_ne!(packet[4] & 0x80, 0);
                let decoded = rx
                    .decode(w as u32, h as u32, packet.into())
                    .unwrap()
                    .unwrap();
                for (line, source) in decoded.chunks_exact(row).zip(page.chunks_exact(stride)) {
                    assert!(line == &source[..row]);
                }
                if let Some((image, checksum)) = &saved {
                    assert_eq!(image_checksum(image), *checksum);
                } else {
                    saved = Some((decoded.clone(), image_checksum(&decoded)));
                }
                std::mem::swap(&mut page, &mut previous);
                page.copy_from_slice(&previous);
            }
        }
        fn image_checksum(data: &Bytes) -> u64 {
            data.iter()
                .step_by(251)
                .fold(0u64, |v, &n| v.rotate_left(1) ^ u64::from(n))
        }
    }

    #[test]
    fn two_panes_scroll_independently_without_guessing_new_pixels() {
        let tx = Desktop::default();
        let rx = Desktop::default();
        let (w, h) = (1024, 512);
        let row = w * 4;
        let stride = row + 64;
        let mut seed = 38923u32;
        let original: Vec<_> = (0..stride * h)
            .map(|_| {
                seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                (seed >> 24) as u8
            })
            .collect();
        let prepare = |p: &[u8]| {
            tx.prepare(w as u32, h as u32, stride, p, 20_000, |b| {
                rx.store(b);
                true
            })
        };
        for _ in 0..3 {
            assert!(prepare(&original).is_none());
        }
        tx.confirm(1);
        let mut page = original.clone();
        // Two independently scrolled panes and a fixed sidebar. Newly
        // exposed rows must be sent literally. Include a changed caret.
        for y in 0..h {
            for (range, dy) in [(64 * 4..640 * 4, 89), (640 * 4..row, -65)] {
                let dst = &mut page[y * stride..][range.clone()];
                if let Some(src) = y.checked_add_signed(dy).filter(|&sy| sy < h) {
                    dst.copy_from_slice(&original[src * stride..][range]);
                } else {
                    dst.fill(31);
                }
            }
        }
        page[173 * stride + 871 * 4] ^= 7;
        let packet = prepare(&page).expect("both verified displacements should fit");
        let decoded = rx
            .decode(w as u32, h as u32, packet.into())
            .unwrap()
            .unwrap();
        for (line, expected) in decoded.chunks_exact(row).zip(page.chunks_exact(stride)) {
            assert_eq!(line, &expected[..row]);
        }
        for line in page.chunks_exact_mut(stride) {
            line[..row].reverse();
        }
        assert!(
            prepare(&page).is_none(),
            "new detail must fall back to video"
        );
    }

    #[test]
    fn exact_vertical_scroll_in_both_directions_and_fixed_sidebar() {
        let tx = Desktop::default();
        let rx = Desktop::default();
        let (w, h) = (640, 360);
        let row = 4 * w;
        let mut p = vec![0u8; row * h];
        let mut seed = 91825u32;
        for (y, line) in p.chunks_exact_mut(row).enumerate() {
            if y > 30 && y < 334 {
                for b in &mut line[120 * 4..540 * 4] {
                    seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                    *b = (seed >> 24) as u8;
                }
            }
        }
        for _ in 0..3 {
            tx.prepare(w as u32, h as u32, row, &p, 40_000, |b| {
                rx.store(b);
                true
            });
        }
        tx.confirm(1);
        for dy in [7i32, -9, 3, -11, 5, 5, 5] {
            let old = p.clone();
            for y in 31..334 {
                let src = ((y as i32 - 31 + dy).rem_euclid(303) + 31) as usize;
                p[y * row..(y + 1) * row].copy_from_slice(&old[src * row..(src + 1) * row]);
            }
            p[8] += 1;
            let id = tx.capture.lock().unwrap().serial;
            let mut checked = false;
            assert!(tx
                .prepare_ordered(
                    (w as u32, h as u32),
                    row,
                    &p,
                    40_000,
                    |_, _| false,
                    || {
                        checked = true;
                        false
                    }
                )
                .is_none());
            assert!(
                checked && tx.current(id),
                "a busy encoder cannot advance an unpublished scroll"
            );
            let packet = tx
                .prepare(w as u32, h as u32, row, &p, 40_000, |_| false)
                .expect("coherent scroll should fit");
            assert_eq!(
                rx.decode(w as u32, h as u32, Bytes::from(packet))
                    .unwrap()
                    .unwrap()
                    .as_ref(),
                p
            );
        }
        p.fill(17);
        assert!(tx
            .prepare(w as u32, h as u32, row, &p, 40_000, |_| false)
            .is_none());
    }
    #[test]
    fn no_malformed_patch_can_write_outside_image() {
        let desk = Desktop::default();
        desk.store(Base {
            id: 1,
            w: 16,
            h: 16,
            pixels: Bytes::from(vec![0; 1024]),
        });
        for bad in [
            &[0u8, 1, 0, 15, 0, 2, 1, 2, 3, 4, 5, 6, 7, 8][..],
            &[0, 16, 0, 0, 0, 1, 0, 0, 0, 1],
            &[0, 1, 2],
            &[0; 6],
            &[0, 0, 0, 0, 0, 1, 1],
            &[0x80, 0, 0, 0, 0, 1, 0, 1], // copies require a reference advance
        ] {
            assert!(desk.decode(16, 16, packet(1, false, bad)).is_err());
        }
    }
}

#[cfg(test)]
mod constrained {
    use super::*;

    #[test]
    fn ordered_first_picture_checks_negotiation_stride_and_reference() {
        let (w, h) = (2560, 64);
        let row = w as usize * 4;
        let stride = row + 28;
        let mut src = vec![0x91; stride * h as usize];
        for (i, line) in src.chunks_exact_mut(stride).enumerate() {
            line[..row].fill(i as u8);
        }
        let tx = Desktop::default();
        let rx = Desktop::default();
        assert!(tx.first(w, h, stride, &src, MAX_FIRST).is_none());
        tx.set_compact(true);
        assert!(tx.first(1920, h, stride, &src, MAX_FIRST).is_none());
        assert!(tx.first(w, h, stride, &src, 5).is_none());
        assert!(tx.first(w, h, stride, &src[1..], MAX_FIRST).is_none());
        let packet: Bytes = tx.first(w, h, stride, &src, MAX_FIRST).unwrap().into();
        assert!(rx.decode_first(w, h, packet.clone()).is_err());
        rx.set_compact(true);
        assert!(rx.decode_first(w, h + 2, packet.clone()).is_err());
        assert!(rx
            .decode_first(w, h, packet.slice(..packet.len() - 1))
            .is_err());
        let base = rx.decode_first(w, h, packet).unwrap();
        assert_eq!(base.len(), row * h as usize);
        assert!(base
            .chunks_exact(row)
            .zip(src.chunks_exact(stride))
            .all(|(a, b)| a == &b[..row]));
        src[stride * 62 + 14] ^= 0xff;
        let patch = tx.prepare(w, h, stride, &src, 4096, |_| false).unwrap();
        assert!(rx
            .decode(w, h, patch.into())
            .unwrap()
            .unwrap()
            .chunks_exact(row)
            .zip(src.chunks_exact(stride))
            .all(|(a, b)| a == &b[..row]));
        // No relative or zstd fields on v5, no illegal source row on v6.
        let mut bad = Vec::new();
        bad.put_u32(1);
        bad.put_u32(RELATIVE | ADVANCE | 8);
        bad.extend_from_slice(&block::compress(&[0x80, 2, 0, 1, 0, 1, 0xff, 0xf0]));
        assert!(rx.decode(w, h, bad.clone().into()).is_err());
        bad[4] |= 0x20;
        assert!(rx.decode(w, h, bad.clone().into()).is_err());
        rx.set_compact(false);
        assert!(rx.decode(w, h, bad.into()).is_err());
    }

    #[test]
    fn compact_pane_offers_its_first_video_fallback_without_waiting_for_more_scans() {
        for (w, compact, expected) in [(2560, true, 1), (1920, true, 3), (2560, false, 3)] {
            let tx = Desktop::default();
            tx.set_compact(compact);
            let src = vec![0; (w * 64 * 4) as usize];
            let mut offered = Vec::new();
            for scan in 1..=4 {
                let update = tx.prepare(w, 64, w as usize * 4, &src, 8192, |_| {
                    offered.push(scan);
                    true
                });
                assert!(update.is_none());
            }
            assert_eq!(offered, [expected]);
        }
    }

    #[test]
    fn compact_pane_with_irregular_spaces_fits_one_patch_and_preserves_overlays() {
        let (w, h) = (2560usize, 1440usize);
        let row = w * 4;
        let mut pixels = vec![0; h * row];
        let mut seed = 12345u32;
        for (y, line) in pixels.chunks_exact_mut(row).enumerate() {
            // Fixed sidebars. Empty blocks between glyphs have two valid
            // sources, but a different division into runs on every row.
            line[..6 * BLOCK].fill(y as u8);
            line[30 * BLOCK..].fill((y + 97) as u8);
            for x in 6..30 {
                seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                if x == 6 || x == 29 || seed >> 31 != 0 {
                    line[x * BLOCK..x * BLOCK + 12].fill((y % 253 + 1) as u8);
                }
            }
        }
        let base = Base {
            id: 1,
            w: w as u32,
            h: h as u32,
            pixels: pixels.into(),
        };
        let mut next = base.pixels.to_vec();
        for y in 36..h - 40 {
            let x = y * row + 6 * BLOCK;
            let from = x + 13 * row;
            next[x..x + 24 * BLOCK].copy_from_slice(&base.pixels[from..from + 24 * BLOCK]);
        }
        // A caret inside the scrolling pane and an unrelated change in
        // the sidebar must both survive, including at sub-block positions.
        for pos in [400 * row + 9 * BLOCK + 20, 930 * row + 4 * BLOCK + 8] {
            next[pos..pos + 8].fill(255);
        }
        let patch = encode(&base, &next, row, 2048, Some(13), Encoding::Compact)
            .expect("blank gaps must not fragment a verified scroll");
        let rx = Desktop::default();
        rx.set_compact(true);
        rx.store(base);
        let decoded = rx
            .decode(w as u32, h as u32, patch.into())
            .unwrap()
            .unwrap();
        assert!(decoded.as_ref() == next);
    }

    #[test]
    fn sparse_text_with_caret_scrolls_without_a_lossy_refresh() {
        let (w, h) = (3840, 2160);
        let stride = w * 4;
        let mut src = vec![0; stride * h];
        // A mix of repeated thin glyphs, whitespace and row counters.
        for y in 41..(h - 52) {
            for k in 0..22 {
                if (y ^ k) % 7 < 3 {
                    continue;
                }
                let i = stride * y + (450 + k * 90 + y % 17) * 4;
                src[i..i + 8].fill((1 + (y + k) % 254) as u8);
            }
        }
        let mut dst = src.clone();
        dst[stride * 41..stride * (h - 52)].rotate_left(16 * stride);
        for y in 1201..1249 {
            dst[stride * y + 10120..stride * y + 10128].fill(255);
        }
        let tx = Desktop::default();
        let rx = Desktop::default();
        tx.set_compact(true);
        rx.set_compact(true);
        let budget = 2_000_000 / 8 / 60;
        let offer = |frame: &[u8]| {
            tx.prepare(w as u32, h as u32, stride, frame, budget, |base| {
                rx.store(base);
                true
            })
        };
        for _ in 0..3 {
            assert!(offer(&src).is_none());
        }
        tx.confirm(1);
        let update = offer(&dst).expect("sparse scroll should fit");
        let decoded = rx
            .decode(w as u32, h as u32, update.into())
            .unwrap()
            .unwrap();
        assert!(decoded.as_ref() == dst);
    }

    #[test]
    fn verified_4k_scanlines_fit_a_two_megabit_frame() {
        let (w, h) = (3840, 2160);
        let stride = w * 4;
        let mut seed = 3948u32;
        let mut src = vec![0; stride * h];
        for p in src.as_chunks_mut::<4>().0 {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            p.copy_from_slice(&seed.to_le_bytes());
        }
        let tx = Desktop::default();
        let rx = Desktop::default();
        tx.set_compact(true);
        rx.set_compact(true);
        let budget = 2_000_000 / 8 / 60;
        let offer = |frame: &[u8]| {
            tx.prepare(w as u32, h as u32, stride, frame, budget, |base| {
                rx.store(base);
                true
            })
        };
        for _ in 0..3 {
            assert!(offer(&src).is_none());
        }
        tx.confirm(1);
        for shift in [9, 15, 32] {
            src.rotate_left(stride * shift);
            let update = offer(&src).expect("verified vertical runs should fit without H.264");
            assert!(update.len() <= budget);
            let decoded = rx
                .decode(w as u32, h as u32, update.into())
                .unwrap()
                .unwrap();
            assert!(decoded.as_ref() == src);
        }
    }

    #[test]
    fn indexed_uhd_patch_roundtrips_shaded_text_and_is_not_sent_to_v6() {
        let w = 2560u32;
        let h = 32u32;
        let row = w as usize * 4;
        let original = vec![0u8; row * h as usize];
        let base = Base {
            id: 53,
            w,
            h,
            pixels: original.clone().into(),
        };
        let mut pixels = original;
        let mut seed = 17u32;
        for pixel in pixels[..6 * row].as_chunks_mut::<4>().0 {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            let c = (seed >> 24) as u8;
            pixel.copy_from_slice(&[c, c, c, 255]);
        }
        let legacy = encode(&base, &pixels, row, MAX_PATCH, None, Encoding::Compact).unwrap();
        let indexed = encode(
            &base,
            &pixels,
            row,
            legacy.len() * 4 / 5,
            None,
            Encoding::Indexed {
                dictionary: None,
                sparse: false,
            },
        )
        .expect("recurring edge colours must fit the smaller budget");
        assert!(indexed.len() < legacy.len());
        let viewer = Desktop::default();
        viewer.set_compact(true);
        viewer.store(base);
        assert!(viewer.decode(w, h, Bytes::from(indexed.clone())).is_err());
        viewer.set_indexed(true);
        assert_eq!(
            viewer.decode(w, h, indexed.into()).unwrap().unwrap(),
            pixels
        );
        assert_eq!(viewer.decode(w, h, legacy.into()).unwrap().unwrap(), pixels);
    }
}

#[cfg(test)]
mod repair_tests;
