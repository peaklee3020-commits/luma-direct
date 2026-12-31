use anyhow::{ensure, Result};
use bytes::{Buf, BufMut, Bytes, BytesMut};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

pub const INFO: u32 = 1;
pub const APPROVE: u32 = 2;
pub const LIVE: u32 = 3;
pub const END: u32 = 4;
pub const READY: u32 = 5;
pub const ADAPTIVE: u32 = 1;
pub const MAP: u32 = 2;
pub const TCP_ONLY: u32 = 4;
// Local transport policy; negotiated on the authenticated route stream.
pub const UDP_ONLY: u32 = 512;
pub const VIEW_ONLY: u32 = 8;
pub const SHARP: u32 = 16;
pub const AUDIO: u32 = 32;
pub const CLIP: u32 = 64;
pub const FILES: u32 = 256;
pub const CAN_TRUST: u32 = 128; // only on local approval events
pub const ENROLLED: u32 = 6;
pub const LOCKOUT: u32 = 7;
pub const RECONNECTING: u32 = 9;
pub const RESUMED: u32 = 10;
pub const INPUT_ACK: u8 = 12;
pub const GOODBYE: u8 = 13;
pub const RGB_READY: u8 = 14;
pub const PRESENTATION: u8 = 16;
pub const DISPLAY_LIST: u8 = 17;
pub const DISPLAY_SELECT: u8 = 18;
pub const DISPLAY_ACK: u8 = 19;
pub const DETAIL: u8 = 20;
pub const FRAME_PROGRESS: u8 = 21;
pub const PROGRESS_MIN: usize = 256 * 1024;
pub const PROGRESS_STEP: usize = 64 * 1024;
pub const FILE_PACKET: u8 = 15;
pub const NEW_PIN: u32 = 8; // local UI only
pub const SOUND: u8 = 7;
pub const COPY: u8 = 8;
pub const COPY_ACK: u8 = 9;
pub const COPY_WRITTEN: u8 = 10;
pub const COPY_SKIPPED: u8 = 11;
pub const MOVE: u32 = 1;
pub const RESET: u32 = 6;
pub const IME: u32 = 7;
pub const MAX_VIDEO: usize = 8 * 1024 * 1024;
pub const VIDEO: u8 = 1;
pub const INPUT: u8 = 2;
pub const PING: u8 = 3;
pub const PONG: u8 = 4;
pub const RESYNC: u8 = 5;
pub const ACK: u8 = 6;
pub const PREFIX: usize = 5;
pub const META: usize = 14;

#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct Config {
    pub platform: u32,
    pub max_edge: u32,
    pub fps: u32,
    pub mbps: u32,
    pub codec: u32,
    pub flags: u32,
}
impl Config {
    // Bit 7 is a wire capability only in the new ALPN. Keep it distinct
    // from the local-only CAN_TRUST bit in every config exposed to native UI.
    pub fn encode_to(self, modern: bool) -> [u8; 8] {
        let mut out = self.encode();
        if modern && self.flags & (FILES | CLIP | VIEW_ONLY) == FILES | CLIP {
            out[7] |= 0x80;
        }
        out
    }
    pub fn decode_from(mut b: [u8; 8], modern: bool) -> Result<Self> {
        let file = b[7] & 0x80 != 0;
        b[7] &= 0x7f;
        let mut cfg = Self::decode(b)?;
        if file {
            ensure!(modern && cfg.flags & CLIP != 0, "未协商文件传输");
            cfg.flags |= FILES;
        }
        Ok(cfg)
    }
    pub fn validate(self) -> Result<Self> {
        ensure!(
            matches!(self.platform, 1 | 2)
                && (640..=4096).contains(&self.max_edge)
                && (15..=120).contains(&self.fps)
                && (2..=150).contains(&self.mbps)
                && self.codec <= 2
                && self.flags & !(127 | FILES | UDP_ONLY) == 0
                && self.flags & (UDP_ONLY | TCP_ONLY) != (UDP_ONLY | TCP_ONLY),
            "无效的画质参数"
        );
        Ok(self)
    }
    pub fn encode(self) -> [u8; 8] {
        let [hi, lo] = (self.max_edge as u16).to_be_bytes();
        [
            2,
            self.platform as u8,
            hi,
            lo,
            self.fps as u8,
            self.mbps as u8,
            self.codec as u8,
            (self.flags & 127) as u8,
        ]
    }
    pub fn decode(b: [u8; 8]) -> Result<Self> {
        ensure!(b[0] == 2, "版本不兼容");
        Self {
            platform: b[1] as u32,
            max_edge: u16::from_be_bytes([b[2], b[3]]) as u32,
            fps: b[4] as u32,
            mbps: b[5] as u32,
            codec: b[6] as u32,
            flags: b[7] as u32,
        }
        .validate()
    }
    pub fn negotiate(mut self, host: Config) -> Config {
        self.max_edge = self.max_edge.min(host.max_edge);
        self.mbps = self.mbps.min(host.mbps);
        self.fps = self.fps.min(host.fps);
        self.flags |= host.flags & (VIEW_ONLY | TCP_ONLY);
        self.flags &= !(AUDIO | CLIP | FILES) | host.flags;
        if self.flags & VIEW_ONLY != 0 {
            self.flags &= !CLIP;
        }
        if self.flags & CLIP == 0 {
            self.flags &= !FILES;
        }
        if self.codec == 1 || host.codec == 1 {
            self.codec = 1;
        } else if host.codec == 2 {
            self.codec = 2;
        }
        self
    }
}

#[derive(Copy, Clone, Default, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct Input {
    pub kind: u32,
    pub x: i32,
    pub y: i32,
}
impl Input {
    pub fn valid(&self) -> bool {
        match self.kind {
            MOVE => (0..=65535).contains(&self.x) && (0..=65535).contains(&self.y),
            2 => self.x.unsigned_abs() <= 32767 && self.y.unsigned_abs() <= 32767,
            3 => (1..=5).contains(&self.x) && matches!(self.y, 0 | 1),
            4 => self.x.unsigned_abs() <= 12000 && self.y.unsigned_abs() <= 12000,
            5 => (4..=231).contains(&self.x) && matches!(self.y, 0 | 1),
            RESET => true,
            IME => self.x == 0 && self.y == 0,
            _ => false,
        }
    }
    // USB HID modifier usages, with distinct left/right variants.
    pub fn remap(mut self, source: u32, dest: u32, enabled: bool) -> Self {
        if enabled && self.kind == 5 && (224..232).contains(&self.x) && source != dest {
            let table = if source == 1 {
                [2, 1, 3, 0]
            } else {
                [3, 1, 0, 2]
            };
            self.x = (self.x & !3) + table[(self.x & 3) as usize];
        }
        self
    }
    pub fn encode(self, seq: u32) -> Bytes {
        let mut b = packet(INPUT, 13);
        b.put_u32(seq);
        b.put_u8(self.kind as u8);
        b.put_i32(self.x);
        b.put_i32(self.y);
        b.freeze()
    }
    pub fn decode(mut b: Bytes) -> Result<(u32, Self)> {
        ensure!(b.len() == 13, "输入格式错误");
        let seq = b.get_u32();
        let input = Self {
            kind: b.get_u8() as u32,
            x: b.get_i32(),
            y: b.get_i32(),
        };
        ensure!(input.valid(), "无效输入");
        Ok((seq, input))
    }
}

pub struct Frame {
    // Derived by the local decoder, never serialized.
    pub upload: crate::desktop::Upload,
    pub data: Bytes,
    pub width: u32,
    pub height: u32,
    pub codec: u32,
    pub key: bool,
}
impl Frame {
    pub fn encode(data: &[u8], width: u32, height: u32, codec: u32, key: bool, seq: u32) -> Bytes {
        let mut b = packet(VIDEO, META + data.len());
        b.put_u32(seq);
        b.put_u32(width);
        b.put_u32(height);
        b.put_u8(codec as u8);
        b.put_u8(key as u8);
        b.extend_from_slice(data);
        b.freeze()
    }
    pub fn decode(mut b: Bytes, edge: u32) -> Result<(u32, Self)> {
        ensure!(
            b.len() > META && b.len() <= MAX_VIDEO + META,
            "视频大小错误"
        );
        let seq = b.get_u32();
        let (width, height, codec, key) = (b.get_u32(), b.get_u32(), b.get_u8() as u32, b.get_u8());
        ensure!(
            (16..=edge).contains(&width)
                && (16..=edge).contains(&height)
                && (width | height) & 1 == 0
                && (matches!(codec, 1 | 2)
                    || (codec == crate::desktop::RGB && key == 0)
                    || (codec == crate::desktop::RGB_FIRST
                        && key == 1
                        && seq == 1
                        && b.len() <= crate::desktop::MAX_FIRST))
                && key <= 1,
            "视频参数错误"
        );
        ensure!(
            matches!(codec, crate::desktop::RGB | crate::desktop::RGB_FIRST)
                || b.starts_with(&[0, 0, 1])
                || b.starts_with(&[0, 0, 0, 1]),
            "需要 Annex B 视频"
        );
        Ok((
            seq,
            Self {
                width,
                height,
                codec,
                upload: Default::default(),
                key: key == 1,
                data: b,
            },
        ))
    }
}
pub enum Media {
    Video(Frame),
    Input(Input),
    // Never serialized. These tags let the consumer discard queued work
    // for the old screen without stealing the decoder's outstanding leases.
    DisplayKey(u32, Frame),
    DisplayInput(u32, Input),
}

pub fn packet(tag: u8, len: usize) -> BytesMut {
    let mut b = BytesMut::with_capacity(len + PREFIX);
    b.put_u8(tag);
    b.put_u32(len as u32);
    b
}
pub fn small(tag: u8, value: u32) -> Bytes {
    let mut b = packet(tag, 4);
    b.put_u32(value);
    b.freeze()
}
pub fn frame_progress(seq: u32, received: u32) -> Bytes {
    let mut b = packet(FRAME_PROGRESS, 8);
    b.put_u32(seq);
    b.put_u32(received);
    b.freeze()
}
pub async fn read<R: AsyncRead + Unpin>(rx: &mut R, host: bool) -> Result<(u8, Bytes)> {
    read_progress(rx, host, 0, |_, _| {}).await
}
pub async fn read_progress<R: AsyncRead + Unpin>(
    rx: &mut R,
    host: bool,
    expected: u32,
    mut progress: impl FnMut(u32, u32),
) -> Result<(u8, Bytes)> {
    let tag = rx.read_u8().await?;
    let n = rx.read_u32().await? as usize;
    ensure!(
        match tag {
            VIDEO => !host && n > META && n <= MAX_VIDEO + META,
            INPUT => host && n == 13,
            DISPLAY_LIST => !host && (28..=268).contains(&n) && (n - 12).is_multiple_of(16),
            DISPLAY_SELECT => host && n == 8,
            DISPLAY_ACK => host && n == 4,
            DETAIL => !host && crate::still::valid_chunk(n),
            PRESENTATION => host && n == 16,
            INPUT_ACK => !host && n == 4,
            GOODBYE => n == 4,
            FRAME_PROGRESS => host && n == 8,
            ACK | RESYNC | RGB_READY => host && n == 4,
            PING | PONG | COPY_ACK | COPY_WRITTEN | COPY_SKIPPED => n == 4,
            SOUND => !host && (5..=1004).contains(&n),
            COPY => (10..=crate::exchange::CHUNK + 9).contains(&n),
            FILE_PACKET => (5..=crate::files::MAX_WIRE).contains(&n),
            _ => false,
        },
        "不支持的数据包"
    );
    let mut b = BytesMut::with_capacity(n);
    let mut reported = META;
    let large = tag == VIDEO && expected != 0 && n > META + PROGRESS_MIN;
    while b.len() < n {
        let used = b.len();
        ensure!(
            rx.take((n - used) as u64).read_buf(&mut b).await? > 0,
            "对方已断开"
        );
        // An in-order PONG cannot pass the current picture. Only count
        // whole increments for the expected frame and a negotiated format.
        // Full frame validation and display credits remain independent.
        if large
            && b.len() < n
            && b.len() >= reported + PROGRESS_STEP
            && b[..4] == expected.to_be_bytes()
            && b[META - 1] <= 1
            && match u32::from(b[META - 2]) {
                1 | 2 => b[META..].starts_with(&[0, 0, 1]) || b[META..].starts_with(&[0, 0, 0, 1]),
                crate::desktop::RGB => b[META - 1] == 0,
                crate::desktop::RGB_FIRST => {
                    b[META - 1] == 1 && expected == 1 && n <= META + crate::desktop::MAX_FIRST
                }
                _ => false,
            }
        {
            reported = b.len();
            progress((reported - META) as u32, (n - META) as u32);
        }
    }
    Ok((tag, b.freeze()))
}
pub async fn send<W: AsyncWrite + Unpin>(writer: &mut W, b: &[u8]) -> Result<()> {
    writer.write_all(b).await?;
    writer.flush().await?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mappings_are_reversible() {
        for usage in 4..=231 {
            let key = Input {
                kind: 5,
                x: usage,
                y: 1,
            };
            assert_eq!(key.remap(1, 2, true).remap(2, 1, true), key);
            assert_eq!(key.remap(2, 2, true), key);
            assert_eq!(key.remap(1, 2, false), key);
        }
        let key = |x| Input { kind: 5, x, y: 0 };
        assert_eq!(key(227).remap(1, 2, true), key(224));
        assert_eq!(key(231).remap(2, 1, true), key(230));
        assert_eq!(key(226).remap(1, 2, true), key(227));
    }
    #[tokio::test]
    async fn reject_oversize_before_reading_body() {
        let bad = packet(VIDEO, MAX_VIDEO + META + 1);
        assert!(read(&mut &bad[..5], false).await.is_err());
        assert!(read(&mut &small(VIDEO, 0)[..], true).await.is_err());
        assert!(!Input {
            kind: 2,
            x: i32::MIN,
            y: 0
        }
        .valid());
    }
    #[tokio::test]
    async fn large_frames_report_real_bytes_without_exposing_incomplete_frames() {
        use crate::desktop::{RGB_FIRST, V6_FIRST};
        for (codec, seq, expected, size, report) in [
            (RGB_FIRST, 1, 1, V6_FIRST + 1, true),
            (RGB_FIRST, 1, 1, PROGRESS_MIN, false),
            (RGB_FIRST, 2, 2, V6_FIRST + 1, false),
            (1, 1, 1, V6_FIRST + 1, true),
            (2, 23, 23, PROGRESS_MIN + 1, true),
            (1, 23, 22, V6_FIRST + 1, false),
            (1, 7, 7, PROGRESS_MIN, false),
            (31, 4, 4, V6_FIRST + 1, false),
        ] {
            let mut pixels = vec![24; size];
            pixels[..4].copy_from_slice(&[0, 0, 0, 1]);
            let data = Frame::encode(&pixels, 3840, 2160, codec, true, seq);
            let (mut tx, mut rx) = tokio::io::duplex(8191);
            let mut notes = Vec::new();
            let (sent, received) = tokio::join!(
                send(&mut tx, &data),
                read_progress(&mut rx, false, expected, |n, total| {
                    assert_eq!(total as usize, size);
                    notes.push(n as usize)
                })
            );
            sent.unwrap();
            let (tag, frame) = received.unwrap();
            assert_eq!(tag, VIDEO);
            assert_eq!(&frame[..], &data[PREFIX..]);
            assert_eq!(!notes.is_empty(), report);
            assert!(notes.iter().all(|&n| (PROGRESS_STEP..size).contains(&n)));
            assert!(notes.windows(2).all(|n| n[1] - n[0] >= PROGRESS_STEP));
        }
        assert!(
            read(&mut &frame_progress(1, PROGRESS_STEP as u32)[..], false)
                .await
                .is_err()
        );
    }
    #[test]
    fn files_require_both_permissions_new_peers_and_input_access() {
        let open = Config {
            platform: 1,
            max_edge: 1920,
            fps: 60,
            mbps: 40,
            codec: 1,
            flags: CLIP | FILES,
        };
        assert!(open.validate().is_ok());
        let wire = open.encode_to(true);
        assert_eq!(Config::decode_from(wire, true).unwrap(), open);
        assert!(Config::decode_from(wire, false).is_err());
        assert_eq!(
            Config::decode_from(open.encode_to(false), false)
                .unwrap()
                .flags,
            CLIP
        );
        assert!(Config {
            flags: CAN_TRUST,
            ..open
        }
        .validate()
        .is_err());
        for a in [0, CLIP, FILES, CLIP | FILES, CLIP | FILES | VIEW_ONLY] {
            for b in [0, CLIP, FILES, CLIP | FILES, CLIP | FILES | VIEW_ONLY] {
                let got = Config { flags: a, ..open }.negotiate(Config { flags: b, ..open });
                assert_eq!(
                    got.flags & FILES != 0,
                    a == CLIP | FILES && b == CLIP | FILES
                );
            }
        }
    }
    #[test]
    fn limits_and_view_only_are_enforced() {
        let host = Config {
            platform: 1,
            max_edge: 1920,
            mbps: 20,
            fps: 60,
            codec: 1,
            flags: VIEW_ONLY,
        };
        let client = Config {
            platform: 2,
            max_edge: 3840,
            mbps: 80,
            fps: 120,
            codec: 2,
            flags: MAP,
        };
        let agreed = Config::decode(client.encode()).unwrap().negotiate(host);
        assert_eq!(
            agreed,
            Config {
                platform: 2,
                flags: VIEW_ONLY | MAP,
                ..host
            }
        );
    }
}
