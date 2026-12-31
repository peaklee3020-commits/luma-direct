//! Optional still detail. Send only after the native capture pipeline has
//! settled, off the video clock. Any new picture supersedes an unfinished one.
//! The viewer also checks the RTP timestamp before it can use any of the RGB.
use super::rtc::RtcPeer;
use crate::still::StillPipe;
use anyhow::Result;
use bytes::Bytes;
use std::sync::atomic::{AtomicU32, Ordering::Relaxed};
use std::time::{Duration, Instant};

const HEADER: usize = 20;
const MESSAGE: usize = 12 * 1024;
const CAP: usize = 4 * 1024 * 1024;

pub struct Image {
    seq: u32,
    w: u16,
    h: u16,
    data: Vec<u8>,
}

impl Image {
    pub async fn receive(pipe: &StillPipe, latest: &AtomicU32, target: &AtomicU32) -> Self {
        loop {
            let (seq, w, h, pixels) = pipe.web_photo().await;
            if latest.load(Relaxed) != seq {
                continue;
            }
            let limit = budget(target.load(Relaxed));
            let Ok(Some(data)) = tokio::task::spawn_blocking(move || compress(pixels, limit)).await
            else {
                continue;
            };
            if latest.load(Relaxed) == seq {
                return Self {
                    seq,
                    w: w as u16,
                    h: h as u16,
                    data,
                };
            }
        }
    }
    fn packet(&self, stamp: u32, offset: usize) -> Vec<u8> {
        let chunk = &self.data[offset..self.data.len().min(offset + MESSAGE - HEADER)];
        let mut packet = Vec::with_capacity(HEADER + chunk.len());
        packet.extend_from_slice(b"LDR1");
        packet.extend_from_slice(&stamp.to_be_bytes());
        packet.extend_from_slice(&self.w.to_be_bytes());
        packet.extend_from_slice(&self.h.to_be_bytes());
        packet.extend_from_slice(&(self.data.len() as u32).to_be_bytes());
        packet.extend_from_slice(&(offset as u32).to_be_bytes());
        packet.extend_from_slice(chunk);
        packet
    }
}

// Keep the optional transfer smaller than half a second's video budget.
fn budget(kbps: u32) -> usize {
    (kbps.min(150_000) as usize * 125 / 2).min(CAP)
}
fn compress(pixels: Bytes, limit: usize) -> Option<Vec<u8>> {
    // Reuse the native raw LZ4 block format. Alpha is ignored by the viewer.
    let data = lz4_flex::block::compress(&pixels);
    (data.len() <= limit).then_some(data)
}

pub struct Transfer {
    frame: Option<Image>,
    offset: usize,
    stamp: u32,
    started: Instant,
    pub due: Instant,
}
impl Transfer {
    pub fn new(now: Instant) -> Self {
        Self {
            frame: None,
            offset: 0,
            stamp: 0,
            started: now,
            due: now,
        }
    }
    pub fn offer(&mut self, image: Image, seq: u32, stamp: u32) {
        if image.seq == seq {
            self.frame = Some(image);
            self.offset = 0;
            self.stamp = stamp;
            self.started = Instant::now();
            self.due = self.started;
        }
    }
    pub fn enabled(&self) -> bool {
        self.frame.is_some()
    }
    pub fn cancel(&mut self) {
        self.frame = None
    }
    pub fn advance(&mut self, peer: &mut RtcPeer, seq: u32, kbps: u32) -> Result<()> {
        let Some(image) = &self.frame else {
            return Ok(());
        };
        let now = Instant::now();
        if image.seq != seq
            || image.data.len() > budget(kbps)
            || now.duration_since(self.started) > Duration::from_secs(2)
        {
            self.cancel();
            return Ok(());
        }
        let packet = image.packet(self.stamp, self.offset);
        if !peer.try_detail(&packet)? {
            self.due = now + Duration::from_millis(6);
            return Ok(());
        }
        self.offset += packet.len() - HEADER;
        if self.offset == image.data.len() {
            self.cancel()
        }
        // Leave room for input acknowledgements, audio, and resumed video.
        let micros = packet.len() as u64 * 12_000 / u64::from(kbps.max(2000));
        self.due = now + Duration::from_micros(micros.max(1000));
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn image() -> Image {
        Image {
            seq: 11,
            w: 1280,
            h: 720,
            data: vec![17; MESSAGE * 3 + 5],
        }
    }
    #[test]
    fn every_piece_matches_one_picture_and_one_rtp_instant() {
        let img = image();
        let mut out = vec![];
        while out.len() < img.data.len() {
            let frame = img.packet(u32::MAX, out.len());
            assert!(frame.len() <= MESSAGE);
            assert_eq!(&frame[..8], b"LDR1\xff\xff\xff\xff");
            assert_eq!(&frame[8..12], &[5, 0, 2, 208]);
            assert_eq!(&frame[12..16], &(img.data.len() as u32).to_be_bytes());
            assert_eq!(&frame[16..20], &(out.len() as u32).to_be_bytes());
            out.extend_from_slice(&frame[HEADER..]);
        }
        assert_eq!(out, img.data);
    }
    #[test]
    fn changed_screen_discards_detail_even_after_compression() {
        let mut send = Transfer::new(Instant::now());
        send.offer(image(), 12, 300);
        assert!(!send.enabled());
        send.offer(image(), 11, 300);
        assert!(send.enabled());
        send.cancel();
        assert!(!send.enabled());
        assert_eq!(budget(2000), 125000);
        assert_eq!(budget(150000), CAP);
        assert!(compress(Bytes::from_static(&[1, 2, 3, 4]), 2).is_none());
    }
}
