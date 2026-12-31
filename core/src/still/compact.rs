// Keep adjacent glyphs and their repeats within the same compression window.
// No quantization, subsampling or channel changes. Padding is removed by the
// capture side before a picture reaches this module.
use super::*;
use bytes::{Buf, BufMut};

const STRIP: usize = 128 * 4;
pub(super) const CHUNK: usize = 8192;
const HEADER: usize = 20;
const REFERENCE: u32 = 1 << 31;

pub(crate) fn valid_chunk(n: usize) -> bool {
    (HEADER + 1..=HEADER + CHUNK).contains(&n)
}

pub(crate) fn encode(pixels: &[u8], width: u32) -> Result<Vec<u8>> {
    let row = width as usize * 4;
    let mut packed = Vec::with_capacity(pixels.len());
    for x in (0..row).step_by(STRIP) {
        let end = (x + STRIP).min(row);
        for line in pixels.chunks_exact(row) {
            packed.extend_from_slice(&line[x..end]);
        }
    }
    Ok(zstd::bulk::compress(&packed, 3)?)
}

pub(crate) fn decompress(compressed: &[u8], n: usize) -> Result<Vec<u8>> {
    decompress_using(compressed, n, None)
}

pub(crate) fn decompress_using(
    compressed: &[u8],
    n: usize,
    dictionary: Option<&zstd::dict::DecoderDictionary<'_>>,
) -> Result<Vec<u8>> {
    ensure!(
        zstd::zstd_safe::get_frame_content_size(compressed)
            .ok()
            .flatten()
            == Some(n as u64)
            && zstd::zstd_safe::find_frame_compressed_size(compressed) == Ok(compressed.len()),
        "原色数据长度错误"
    );
    let mut decoder = if let Some(dict) = dictionary {
        zstd::bulk::Decompressor::with_prepared_dictionary(dict)?
    } else {
        zstd::bulk::Decompressor::new()?
    };
    decoder.window_log_max(23)?;
    let packed = decoder.decompress(compressed, n)?;
    ensure!(packed.len() == n, "原色帧长度无效");
    Ok(packed)
}

pub(crate) fn decode(compressed: &[u8], w: u32, h: u32) -> Result<Vec<u8>> {
    let n = raw_len(w, h).ok_or_else(|| anyhow::anyhow!("原色帧尺寸错误"))?;
    let packed = decompress(compressed, n)?;
    let mut pixels = vec![0; n];
    let row = w as usize * 4;
    let mut pos = 0;
    for x in (0..row).step_by(STRIP) {
        let end = (x + STRIP).min(row);
        for line in pixels.chunks_exact_mut(row) {
            line[x..end].copy_from_slice(&packed[pos..pos + end - x]);
            pos += end - x;
        }
    }
    Ok(pixels)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct Header {
    pub(super) seq: u32,
    pub(super) w: u32,
    pub(super) h: u32,
    pub(super) reference: bool,
}
impl Header {
    pub(super) fn parse(bytes: &mut Bytes, edge: u32) -> Result<Self> {
        ensure!(bytes.len() >= 12, "原色数据头不完整");
        let seq = bytes.get_u32();
        let field = bytes.get_u32();
        let reference = field & REFERENCE != 0;
        let w = field & !REFERENCE;
        let h = bytes.get_u32();
        ensure!(
            seq != 0 && w <= edge && h <= edge && (w | h) & 1 == 0 && raw_len(w, h).is_some(),
            "原色图块尺寸错误"
        );
        Ok(Self {
            seq,
            w,
            h,
            reference,
        })
    }
    pub(super) fn put(self, wire: &mut BytesMut) {
        wire.put_u32(self.seq);
        wire.put_u32(self.w | if self.reference { REFERENCE } else { 0 });
        wire.put_u32(self.h);
    }
    pub(super) fn chunk(self, total: usize, offset: usize, data: &[u8]) -> Bytes {
        let mut wire = crate::protocol::packet(crate::protocol::DETAIL, HEADER + data.len());
        self.put(&mut wire);
        wire.put_u32(total as u32);
        wire.put_u32(offset as u32);
        wire.extend_from_slice(data);
        wire.freeze()
    }
}
pub(crate) struct Encoded {
    pub(super) header: Header,
    pub(super) data: Vec<u8>,
}

// TCP shares one ordered stream with video and control. Recheck its metadata
// on every piece. A fresh start supersedes a cancelled idle refresh.
#[derive(Default)]
pub(crate) struct Assembly {
    picture: Option<(Header, usize)>,
    data: Vec<u8>,
}
impl Assembly {
    pub(crate) fn accept(&mut self, mut bytes: Bytes, edge: u32) -> Result<Option<Encoded>> {
        ensure!(valid_chunk(bytes.len()), "原色图块长度错误");
        let header = Header::parse(&mut bytes, edge)?;
        let total = bytes.get_u32() as usize;
        let offset = bytes.get_u32() as usize;
        ensure!(
            (1..=MAX_VIDEO).contains(&total)
                && offset < total
                && bytes.len() == (total - offset).min(CHUNK)
                && offset.is_multiple_of(CHUNK),
            "原色图块越界"
        );
        if offset == 0 {
            self.picture = Some((header, total));
            self.data.clear();
        }
        ensure!(
            self.picture == Some((header, total)) && offset == self.data.len(),
            "原色图块顺序错误"
        );
        self.data.extend_from_slice(&bytes);
        if self.data.len() == total {
            self.picture = None;
            Ok(Some(Encoded {
                header,
                data: std::mem::take(&mut self.data),
            }))
        } else {
            Ok(None)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn strip_layout_preserves_every_channel_and_non_multiple_of_128_widths() {
        for (w, h) in [(16, 96), (1366, 768), (222, 302), (2560, 48), (3840, 36)] {
            let src: Vec<_> = (0..w * h * 4).map(|i| ((i * 23) ^ (i / 7)) as u8).collect();
            let mut z = encode(&src, w).unwrap();
            assert_eq!(decode(&z, w, h).unwrap(), src);
            assert!(decode(&z, w, h + 2).is_err());
            assert!(decode(&z[..z.len() - 1], w, h).is_err());
            z.push(0);
            assert!(decode(&z, w, h).is_err());
        }
    }
    #[test]
    fn tcp_validates_window_order_and_superseding_refinements() {
        let header = Header {
            seq: 7,
            w: 2560,
            h: 1440,
            reference: true,
        };
        let bytes = |h: Header, n: usize, i: usize, data: &[u8]| {
            h.chunk(n, i, data).slice(crate::protocol::PREFIX..)
        };
        let mut a = Assembly::default();
        let data = vec![1; CHUNK];
        let n = CHUNK + 3;
        let first = bytes(header, n, 0, &data);
        let last = bytes(header, n, CHUNK, b"end");
        assert!(a.accept(last.clone(), 2560).is_err());
        assert!(a.accept(first.clone(), 1920).is_err());
        assert!(a
            .accept(bytes(header, MAX_VIDEO + 1, 0, &data), 2560)
            .is_err());
        assert!(a.accept(first.clone(), 2560).unwrap().is_none());
        let next = Header { seq: 8, ..header };
        assert!(a.accept(bytes(next, n, CHUNK, b"end"), 2560).is_err());
        assert!(a.accept(first, 2560).unwrap().is_none());
        let got = a.accept(last.clone(), 2560).unwrap().unwrap();
        assert_eq!(got.data, [&data[..], b"end"].concat());
        assert!(a.accept(last, 2560).is_err());
        assert_eq!(
            a.accept(bytes(next, 3, 0, b"new"), 2560)
                .unwrap()
                .unwrap()
                .data,
            b"new"
        );
    }
}
