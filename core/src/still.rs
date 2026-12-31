//! Idle detail and the lossless desktop reference are separate from the
//! video decoder. A reference is never displayed until its ordered patch.
//! On QUIC use a lower-priority stream. High resolution v6 peers can also
//! trade short pieces between video packets on a TCP fallback.
mod compact;
pub(crate) mod tiles;
use crate::desktop::{Base, Desktop};
use crate::protocol::{Config, Frame, Media, MAX_VIDEO, SHARP};
use anyhow::{ensure, Result};
use bytes::{Bytes, BytesMut};
pub(crate) use compact::{decode as unpack_desktop, encode as pack_desktop};
pub(crate) use compact::{decompress, decompress_using, valid_chunk, Assembly};
use compact::{Encoded, Header};
use lz4_flex::block;
use std::{
    sync::{
        atomic::{AtomicU32, Ordering::Relaxed},
        mpsc::SyncSender,
    },
    time::Duration,
};
use tokio::{
    sync::{mpsc, Mutex},
    time::timeout,
};

const MAX_RAW: usize = 3840 * 2160 * 4;
pub const BGRA: u32 = 3;
struct Photo {
    seq: u32,
    w: u32,
    h: u32,
    pixels: Bytes,
    reference: bool,
    previous: Option<Base>,
}

pub struct StillPipe {
    pub rgb: Desktop,
    seq: AtomicU32,
    outgoing: mpsc::Sender<Bytes>,
    pieces: Mutex<mpsc::Receiver<Bytes>>,
    tx: mpsc::Sender<Photo>,
    rx: Mutex<mpsc::Receiver<Photo>>,
}
pub fn raw_len(w: u32, h: u32) -> Option<usize> {
    if !(16..=4096).contains(&w) || !(16..=4096).contains(&h) {
        return None;
    }
    let n = w as usize * h as usize * 4;
    (n <= MAX_RAW).then_some(n)
}
impl StillPipe {
    pub fn new() -> Self {
        let (tx, rx) = mpsc::channel(1);
        let (outgoing, pieces) = mpsc::channel(1);
        Self {
            seq: 0.into(),
            outgoing,
            pieces: Mutex::new(pieces),
            rgb: Desktop::default(),
            tx,
            rx: Mutex::new(rx),
        }
    }
    pub fn compact(&self) -> bool {
        self.rgb.compact()
    }
    pub fn set_compact(&self, enabled: bool) {
        self.rgb.set_compact(enabled);
    }
    pub fn supports_tcp(&self, config: Config) -> bool {
        self.compact() && config.max_edge >= 2560
    }
    pub async fn next_chunk(&self) -> Bytes {
        self.pieces
            .lock()
            .await
            .recv()
            .await
            .expect("session owns sender")
    }
    pub fn drain_chunks(&self) {
        // The old transport select has ended. No piece can outlive its session.
        if let Ok(mut rx) = self.pieces.try_lock() {
            while rx.try_recv().is_ok() {}
        }
        if let Ok(mut rx) = self.rx.try_lock() {
            while rx.try_recv().is_ok() {}
        }
    }
    pub fn advance(&self, seq: u32) {
        self.seq.store(seq, Relaxed)
    }
    pub fn submit(&self, w: u32, h: u32, stride: usize, buffer: &[u8]) {
        let seq = self.seq.load(Relaxed);
        if seq == 0 || stride < w as usize * 4 {
            return;
        }
        let Some(n) = raw_len(w, h) else { return };
        let Ok(permit) = self.tx.try_reserve() else {
            return;
        };
        let mut pixels = Vec::with_capacity(n);
        for row in buffer.chunks_exact(stride).take(h as usize) {
            pixels.extend_from_slice(&row[..w as usize * 4]);
        }
        if pixels.len() == n {
            permit.send(Photo {
                seq,
                w,
                h,
                pixels: Bytes::from(pixels),
                reference: false,
                previous: None,
            });
        }
    }
    // Browser viewers can only receive a direct snapshot, never the private
    // base picture of a native delta chain. There is one consumer per session.
    pub(crate) async fn web_photo(&self) -> (u32, u32, u32, Bytes) {
        let mut rx = self.rx.lock().await;
        while let Some(photo) = rx.recv().await {
            if !photo.reference && self.seq.load(Relaxed) == photo.seq {
                return (photo.seq, photo.w, photo.h, photo.pixels);
            }
        }
        std::future::pending().await
    }
    pub fn offer(&self, base: Base, previous: Option<Base>) -> bool {
        self.tx
            .try_send(Photo {
                seq: base.id,
                w: base.w,
                h: base.h,
                pixels: base.pixels,
                reference: true,
                previous,
            })
            .is_ok()
    }
    pub async fn run(
        &self,
        host: bool,
        q: Option<&quinn::Connection>,
        config: Config,
        media: &SyncSender<Media>,
        rates: (&AtomicU32, &AtomicU32, &AtomicU32),
        acknowledge: Option<impl Fn(u32)>,
    ) -> Result<()> {
        if config.flags & SHARP == 0 || (q.is_none() && !self.supports_tcp(config)) {
            return std::future::pending().await;
        }
        let (total, target, app_rtt) = rates;
        if !host {
            // TCP pieces arrive through Session::read_loop instead.
            let Some(q) = q else {
                return std::future::pending().await;
            };
            loop {
                let mut stream = q.accept_uni().await?;
                let read = async {
                    let mut raw = [0; 12];
                    stream.read_exact(&mut raw).await.ok()?;
                    let header =
                        Header::parse(&mut Bytes::copy_from_slice(&raw), config.max_edge).ok()?;
                    if header.reference && acknowledge.is_none() {
                        return None;
                    }
                    let data = stream.read_to_end(MAX_VIDEO).await.ok()?;
                    Some(Encoded { header, data })
                };
                let seconds = if self.supports_tcp(config) { 16 } else { 3 };
                let Ok(Some(photo)) = timeout(Duration::from_secs(seconds), read).await else {
                    continue;
                };
                self.receive(photo, media, total, &acknowledge).await?;
            }
        }
        let mut rx = self.rx.lock().await;
        while let Some(photo) = rx.recv().await {
            let Photo {
                seq,
                w,
                h,
                pixels,
                reference,
                previous,
            } = photo;
            let current = || {
                if reference {
                    self.rgb.current(seq)
                } else {
                    self.seq.load(Relaxed) == seq
                }
            };
            if !current() {
                continue;
            }
            let compact = self.compact() && w.max(h) >= 2560;
            let indexed = compact && reference && self.rgb.indexed();
            let compressed = tokio::task::spawn_blocking(move || {
                if indexed {
                    tiles::encode(&pixels, w, h, previous.as_ref())
                } else if compact {
                    compact::encode(&pixels, w)
                } else {
                    Ok(block::compress(&pixels))
                }
            })
            .await??;
            let kbps = target.load(Relaxed).max(2000) as usize;
            let pace = || {
                let rate = kbps.min(target.load(Relaxed).max(2000) as usize);
                if !compact {
                    return rate;
                }
                if let Some(q) = q {
                    let path = q.stats().path;
                    let ms = path.rtt.as_millis().max(1) as u64;
                    if ms >= 35 {
                        // Leave most of the measured window available for
                        // interactive data. Never send the entire anchor at
                        // the user-selected ceiling on a slow path.
                        return rate
                            .min((path.cwnd.saturating_mul(4) / ms).clamp(2000, 10000) as usize);
                    }
                } else if app_rtt.load(Relaxed) >= 35 {
                    return rate.min(6000);
                }
                rate
            };
            // Long transfers are restricted to compact, acknowledged references.
            // A single large idle refresh must not displace interactive video.
            let budget = pace() * 125 * if compact && reference { 12 } else { 1 };
            if compressed.len() > MAX_VIDEO.min(budget) || !current() {
                if compact && reference {
                    self.rgb.reject(seq);
                }
                continue;
            }
            let header = Header {
                seq,
                w,
                h,
                reference,
            };
            let mut stream = if let Some(q) = q {
                let mut s = q.open_uni().await?;
                let _ = s.set_priority(-10);
                let mut raw = BytesMut::with_capacity(12);
                header.put(&mut raw);
                if s.write_all(&raw).await.is_err() {
                    continue;
                }
                Some(s)
            } else {
                None
            };
            let mut due = tokio::time::Instant::now();
            let mut sent = 0;
            let mut stale = false;
            let chunk_size = if stream.is_some() && (!compact || pace() > 10000) {
                16384
            } else {
                compact::CHUNK
            };
            for chunk in compressed.chunks(chunk_size) {
                let now = tokio::time::Instant::now();
                if due > now {
                    tokio::time::sleep_until(due).await;
                }
                if !current() {
                    stale = true;
                    break;
                }
                if let Some(s) = &mut stream {
                    if s.write_all(chunk).await.is_err() {
                        stale = true;
                        break;
                    }
                } else {
                    self.outgoing
                        .send(header.chunk(compressed.len(), sent, chunk))
                        .await?;
                }
                total.fetch_add(chunk.len() as u32, Relaxed);
                sent += chunk.len();
                // Do not catch up with a burst after a blocked socket.
                let rate = pace();
                let delay = Duration::from_micros((chunk.len() * 8000 / rate) as u64);
                due = due.max(tokio::time::Instant::now() - Duration::from_millis(2)) + delay;
            }
            if let Some(mut s) = stream {
                if stale {
                    let _ = s.reset(1u32.into());
                } else {
                    let _ = s.finish();
                }
            }
        }
        Ok(())
    }
    pub(crate) async fn receive(
        &self,
        picture: Encoded,
        media: &SyncSender<Media>,
        total: &AtomicU32,
        acknowledge: &Option<impl Fn(u32)>,
    ) -> Result<()> {
        let Encoded {
            header:
                Header {
                    seq,
                    w,
                    h,
                    reference,
                },
            data: compressed,
        } = picture;
        total.fetch_add(compressed.len() as u32, Relaxed);
        if !reference && seq != self.seq.load(Relaxed) {
            return Ok(());
        }
        let n = raw_len(w, h).ok_or_else(|| anyhow::anyhow!("原色帧参数错误"))?;
        let compact = self.compact() && w.max(h) >= 2560;
        let indexed = compact && reference && self.rgb.indexed();
        let previous = if indexed {
            let id = tiles::previous(&compressed)?;
            if id == 0 {
                None
            } else {
                // A screen change or resync can retire an in-flight snapshot.
                // Never substitute the current desktop for a missing base.
                let Some(base) = self.rgb.reference(id, w, h) else {
                    return Ok(());
                };
                Some(base)
            }
        } else {
            None
        };
        let data = tokio::task::spawn_blocking(move || {
            if indexed {
                tiles::decode(&compressed, w, h, previous.as_ref())
            } else if compact {
                compact::decode(&compressed, w, h)
            } else {
                Ok(block::decompress(&compressed, n)?)
            }
        })
        .await??;
        ensure!(data.len() == n, "原色帧长度无效");
        if reference {
            self.rgb.store(Base {
                id: seq,
                w,
                h,
                pixels: Bytes::from(data),
            });
            if let Some(ready) = acknowledge {
                ready(seq);
            }
        } else if seq == self.seq.load(Relaxed) {
            self.rgb.cancel_prediction();
            let _ = media.try_send(Media::Video(Frame {
                upload: Default::default(),
                data: Bytes::from(data),
                width: w,
                height: h,
                codec: BGRA,
                key: true,
            }));
        }
        Ok(())
    }
}
