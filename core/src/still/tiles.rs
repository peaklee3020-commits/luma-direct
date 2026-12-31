//! Native v7 references. Each scanline is divided into short horizontal runs.
//! A complete picture has base ID zero. A refresh may borrow unchanged runs
//! from one identified, acknowledged picture of exactly the same size.
use super::{decompress_using, raw_len, Base};
use crate::palette::Palette;
use anyhow::{bail, ensure, Context, Result};
use bytes::{Buf, BufMut};

const STRIP: usize = 128 * 4;
const KEEP: u8 = 0;
const INDEX: u8 = 1;
const BGR: u8 = 2;
const BGRA: u8 = 3;
const FILL: u8 = 4;
const COPY_ROW: u8 = 5;
const GRAY: u8 = 6;
const HEIGHT: usize = 64;
const SAMPLE_BYTES: usize = 3 * 1024 * 1024;

fn limit(n: usize, row: usize) -> usize {
    n + row.div_ceil(STRIP) * (n / row)
}

pub(super) fn previous(data: &[u8]) -> Result<u32> {
    ensure!(data.len() > 8, "原色分块头不完整");
    Ok((&data[..4]).get_u32())
}

pub(crate) fn encode(pixels: &[u8], w: u32, h: u32, base: Option<&Base>) -> Result<Vec<u8>> {
    encode_shift(pixels, w, h, base, None, None)
}

// Reversible byte differences. Natural backgrounds have similar channels,
// even where palette lookups almost always miss. Keep alpha verbatim.
fn write_planes(raw: &mut Vec<u8>, pixels: &[[u8; 4]]) {
    let opaque = pixels.iter().all(|p| p[3] == 255);
    raw.push(if opaque { BGR } else { BGRA });
    let start = raw.len();
    let n = pixels.len();
    raw.resize(start + n * if opaque { 3 } else { 4 }, 0);
    let out = &mut raw[start..];
    let mut prev = [0; 3];
    for (i, &[b, g, r, a]) in pixels.iter().enumerate() {
        let vals = [g, b.wrapping_sub(g), r.wrapping_sub(g)];
        for c in 0..3 {
            out[c * n + i] = vals[c].wrapping_sub(prev[c]);
        }
        prev = vals;
        if !opaque {
            out[3 * n + i] = a;
        }
    }
}

fn read_planes(raw: &mut &[u8], dst: &mut [[u8; 4]], opaque: bool) -> Result<()> {
    let n = dst.len();
    let size = n * if opaque { 3 } else { 4 };
    ensure!(raw.len() >= size, "原色分量不足");
    let mut prev = [0u8; 3];
    for (i, pixel) in dst.iter_mut().enumerate() {
        for c in 0..3 {
            prev[c] = prev[c].wrapping_add(raw[c * n + i]);
        }
        let [g, bg, rg] = prev;
        *pixel = [
            bg.wrapping_add(g),
            g,
            rg.wrapping_add(g),
            if opaque { 255 } else { raw[3 * n + i] },
        ];
    }
    raw.advance(size);
    Ok(())
}

// Group adjacent non-flat lines. Walking their columns makes complete
// strokes of a repeated glyph contiguous even at different horizontal
// positions. A photograph uses the reversible row predictor instead.
fn write_columns(
    raw: &mut Vec<u8>,
    colors: &mut Palette,
    src: &[u8],
    row: usize,
    width: usize,
    scratch: &mut Vec<u8>,
    sample: bool,
) {
    let height = src.len().div_ceil(row);
    debug_assert!((1..=HEIGHT).contains(&height));
    scratch.resize(width * height, 0);
    let pixels = scratch.as_chunks_mut::<4>().0;
    for (y, line) in src.chunks(row).enumerate() {
        for (x, p) in line[..width].as_chunks::<4>().0.iter().enumerate() {
            pixels[x * height + y] = *p;
        }
    }
    if pixels
        .iter()
        .all(|&[b, g, r, a]| b == g && g == r && a == 255)
    {
        raw.extend_from_slice(&[GRAY, height as u8]);
        raw.extend(pixels.iter().map(|p| p[0]));
        return;
    }
    let saved = colors.clone();
    let mark = raw.len();
    raw.extend_from_slice(&[INDEX, height as u8]);
    colors.write(scratch, raw);
    if raw.len() - mark - 2 > scratch.len() / 2 {
        raw.truncate(mark);
        *colors = saved;
        if sample {
            return;
        }
        for line in src.chunks(row) {
            write_planes(raw, line[..width].as_chunks::<4>().0);
        }
    }
}

// The raw Zstd dictionary depends only on the immutable prior image.
// Leave out photograph data so the last lines of text have room. Keep a
// fixed prefix even if every region is a photo or a solid fill.
pub(crate) fn samples(base: &Base) -> Vec<u8> {
    pack(&base.pixels, base.w as usize * 4, None, None, true)
}

fn pack(
    pixels: &[u8],
    row: usize,
    base: Option<&Base>,
    shift: Option<isize>,
    sample: bool,
) -> Vec<u8> {
    let h = pixels.len() / row;
    let scroll = base.zip(shift.and_then(|dy| i16::try_from(dy).ok()));
    let mut raw = if sample {
        b"Luma vertical 7".to_vec()
    } else {
        Vec::with_capacity(limit(pixels.len(), row))
    };
    let mut colors = Palette::default();
    let mut scratch = Vec::with_capacity(STRIP * HEIGHT);
    for x in (0..row).step_by(STRIP) {
        if sample && raw.len() >= SAMPLE_BYTES {
            break;
        }
        let end = (x + STRIP).min(row);
        let mut columns = |out: &mut Vec<u8>, start: usize, stop: usize| {
            write_columns(
                out,
                &mut colors,
                &pixels[start * row + x..(stop - 1) * row + end],
                row,
                end - x,
                &mut scratch,
                sample,
            );
        };
        let mut start = 0;
        for y in 0..h {
            let range = y * row + x..y * row + end;
            let line = &pixels[range.clone()];
            let unchanged = base.is_some_and(|b| line == &b.pixels[range]);
            let copy = scroll.filter(|(b, dy)| {
                !unchanged
                    && y.checked_add_signed(*dy as isize)
                        .filter(|&sy| sy < h)
                        .is_some_and(|sy| line == &b.pixels[sy * row + x..sy * row + end])
            });
            if !unchanged && copy.is_none() && line[4..] != line[..line.len() - 4] {
                if y + 1 - start == HEIGHT || y + 1 == h {
                    columns(&mut raw, start, y + 1);
                    start = y + 1;
                }
                continue;
            }
            if start < y {
                columns(&mut raw, start, y);
            }
            start = y + 1;
            if unchanged {
                raw.push(KEEP);
            } else if let Some((_, dy)) = copy {
                raw.push(COPY_ROW);
                raw.put_i16(dy);
            } else {
                raw.push(FILL);
                raw.extend_from_slice(&line[..4]);
            }
        }
    }
    if sample {
        raw.truncate(SAMPLE_BYTES);
    }
    raw
}

// When scrolling moved a pane while the reference was in transit, whole
// unchanged strips can come from a different row of that same reference.
pub(crate) fn encode_shift(
    pixels: &[u8],
    w: u32,
    h: u32,
    base: Option<&Base>,
    shift: Option<isize>,
    dictionary: Option<&zstd::dict::EncoderDictionary<'_>>,
) -> Result<Vec<u8>> {
    ensure!(raw_len(w, h) == Some(pixels.len()), "原色分块尺寸错误");
    let base = base.filter(|b| b.id != 0 && b.w == w && b.h == h && b.pixels.len() == pixels.len());
    let raw = pack(pixels, w as usize * 4, base, shift, false);
    let compressed = if let Some(dict) = dictionary {
        zstd::bulk::Compressor::with_prepared_dictionary(dict)?.compress(&raw)?
    } else {
        zstd::bulk::compress(&raw, if raw.len() <= 8 * 1024 * 1024 { 6 } else { 3 })?
    };
    let mut data = Vec::with_capacity(compressed.len() + 8);
    data.put_u32(base.map_or(0, |b| b.id));
    data.put_u32(raw.len() as u32);
    data.extend_from_slice(&compressed);
    Ok(data)
}

pub(crate) fn decode(data: &[u8], w: u32, h: u32, base: Option<&Base>) -> Result<Vec<u8>> {
    decode_using(data, w, h, base, None)
}

pub(crate) fn decode_using(
    data: &[u8],
    w: u32,
    h: u32,
    base: Option<&Base>,
    dictionary: Option<&zstd::dict::DecoderDictionary<'_>>,
) -> Result<Vec<u8>> {
    let id = previous(data)?;
    let count = raw_len(w, h).context("原色分块尺寸错误")?;
    ensure!(
        match base {
            None => id == 0,
            Some(b) => id != 0 && b.id == id && b.w == w && b.h == h && b.pixels.len() == count,
        },
        "原色分块参考帧不匹配"
    );
    let row = w as usize * 4;
    let mut frame = &data[4..];
    let n = frame.get_u32() as usize;
    let max = limit(count, row);
    ensure!((max - count..=max).contains(&n), "原色分块长度错误");
    let bytes = decompress_using(frame, n, dictionary)?;
    let mut raw = bytes.as_slice();
    let mut result = base.map_or_else(|| vec![0; count], |b| b.pixels.to_vec());
    let mut colors = Palette::default();
    let mut scratch = Vec::with_capacity(STRIP * HEIGHT);
    for x in (0..row).step_by(STRIP) {
        let end = (x + STRIP).min(row);
        let mut y = 0;
        while y < h as usize {
            let dst = &mut result[y * row + x..y * row + end];
            ensure!(!raw.is_empty(), "原色分块不完整");
            match raw.get_u8() {
                KEEP => ensure!(base.is_some(), "独立帧不能引用旧图像"),
                kind @ (BGR | BGRA) => {
                    read_planes(&mut raw, dst.as_chunks_mut::<4>().0, kind == BGR)?
                }
                kind @ (GRAY | INDEX) => {
                    ensure!(!raw.is_empty(), "原色分块缺少高度");
                    let height = raw.get_u8() as usize;
                    ensure!(
                        (1..=HEIGHT).contains(&height) && y + height <= h as usize,
                        "原色分块高度错误"
                    );
                    scratch.resize((end - x) * height, 0);
                    if kind == INDEX {
                        colors.read(&mut raw, &mut scratch)?;
                    } else {
                        ensure!(raw.len() >= scratch.len() / 4, "原色灰阶数据不足");
                        for pixel in scratch.as_chunks_mut::<4>().0 {
                            let v = raw.get_u8();
                            *pixel = [v, v, v, 255];
                        }
                    }
                    let columns = scratch.as_chunks::<4>().0;
                    for dy in 0..height {
                        let line = &mut result[(y + dy) * row + x..(y + dy) * row + end];
                        for (i, pixel) in line.as_chunks_mut::<4>().0.iter_mut().enumerate() {
                            *pixel = columns[i * height + dy];
                        }
                    }
                    y += height;
                    continue;
                }
                COPY_ROW => {
                    ensure!(raw.len() >= 2, "原色分块源行不完整");
                    let src = base.context("原色分块缺少滚动参考帧")?;
                    let sy = y
                        .checked_add_signed(raw.get_i16() as isize)
                        .filter(|&sy| sy < h as usize)
                        .context("原色分块源行越界")?;
                    // Always copy from the immutable prior picture, including
                    // overlapping rows and the short right edge.
                    dst.copy_from_slice(&src.pixels[sy * row + x..sy * row + end]);
                }
                FILL => {
                    ensure!(raw.len() >= 4, "原色填充数据不足");
                    for p in dst.as_chunks_mut::<4>().0 {
                        p.copy_from_slice(&raw[..4]);
                    }
                    raw.advance(4);
                }
                _ => bail!("原色分块标识错误"),
            }
            y += 1;
        }
    }
    ensure!(raw.is_empty(), "原色分块存在多余内容");
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn column_groups_are_bounded_and_wrap_at_a_short_edge() {
        let (w, h) = (137, 133);
        let mut pixels = Vec::new();
        for y in 0..h {
            for x in 0..w {
                let v = ((x * 197 + y * 67) % 256) as u8;
                let pixel = if x < 128 {
                    [v, v, v, 255]
                } else {
                    [v % 7, 41, 50 + v % 7, 221]
                };
                pixels.extend_from_slice(&pixel);
            }
        }
        let packet = encode(&pixels, w, h, None).unwrap();
        assert_eq!(decode(&packet, w, h, None).unwrap(), pixels);
        let raw = zstd::bulk::decompress(&packet[8..], pixels.len()).unwrap();
        assert_eq!(&raw[..2], &[GRAY, 64]);
        for (mode, height) in [(GRAY, 0), (GRAY, 65), (INDEX, 255), (INDEX, 0), (GRAY, 17)] {
            let mut damaged = Vec::new();
            let mut block = vec![0; 16 * 16 + 2];
            block[..2].copy_from_slice(&[mode, height]);
            damaged.put_u32(0);
            damaged.put_u32(block.len() as u32);
            damaged.extend(zstd::bulk::compress(&block, 1).unwrap());
            assert!(decode(&damaged, 16, 16, None).is_err());
        }
    }

    #[test]
    fn shaded_wallpaper_keeps_its_low_colour_differences_and_exact_alpha() {
        let (w, h) = (1290, 256);
        let mut seed = 541u32;
        let mut pixels = Vec::new();
        for y in 0..h {
            for x in 0..w {
                seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                let lum = (x / 24 + y / 8 + (seed >> 28)) as u8;
                let hue = (seed % 3) as u8;
                let a = if y % 3 == 0 { 250 } else { 255 };
                pixels.extend_from_slice(&[lum + 74, lum + 33 + hue, lum, a]);
            }
        }
        let full = encode(&pixels, w, h, None).unwrap();
        assert_eq!(decode(&full, w, h, None).unwrap(), pixels);
        assert!(full.len() < pixels.len() * 35 / 100, "{}", full.len());
    }

    #[test]
    fn lossless_snapshot_and_refresh_preserve_alpha_and_reuse_textured_edges() {
        for w in [16u32, 130, 1366, 2560, 3840] {
            let h = 64;
            let mut seed = 13u32;
            let mut src = Vec::new();
            for y in 0..h {
                for x in 0..w {
                    seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                    let c = (x % 256) as u8;
                    let p = match y % 4 {
                        0 => seed.to_ne_bytes(),
                        1 => (seed | 0xff000000).to_le_bytes(),
                        2 => [c, c, c, 255],
                        _ => [119, 73, 212, 12],
                    };
                    src.extend_from_slice(&p);
                }
            }
            let full = encode(&src, w, h, None).unwrap();
            assert_eq!(previous(&full).unwrap(), 0);
            assert_eq!(decode(&full, w, h, None).unwrap(), src);
            let base = Base {
                id: 91,
                w,
                h,
                pixels: src.clone().into(),
            };
            *src.last_mut().unwrap() ^= 1;
            let refresh = encode(&src, w, h, Some(&base)).unwrap();
            assert!(refresh.len() < full.len() / 3);
            assert_eq!(previous(&refresh).unwrap(), 91);
            assert!(decode(&refresh, w, h, None).is_err());
            assert!(decode(&refresh, w, h + 2, Some(&base)).is_err());
            assert_eq!(decode(&refresh, w, h, Some(&base)).unwrap(), src);
            let mut wrong = base.clone();
            wrong.id = 92;
            assert!(decode(&refresh, w, h, Some(&wrong)).is_err());
            for i in 0..refresh.len() {
                assert!(decode(&refresh[..i], w, h, Some(&base)).is_err());
            }
        }
    }
    #[test]
    fn copies_use_the_immutable_picture_even_on_a_partial_right_edge() {
        let (w, h) = (130, 70);
        let row = w as usize * 4;
        let mut state = 43u32;
        let pixels: Vec<u8> = (0..row * h as usize)
            .map(|_| {
                state = state.wrapping_mul(1664525).wrapping_add(1013904223);
                (state >> 24) as u8
            })
            .collect();
        let base = Base {
            id: 105,
            w,
            h,
            pixels: pixels.into(),
        };
        for dy in [-9isize, 11] {
            let mut moved = base.pixels.to_vec();
            for (y, line) in moved.chunks_exact_mut(row).enumerate() {
                if let Some(sy) = y.checked_add_signed(dy).filter(|&v| v < h as usize) {
                    line.copy_from_slice(&base.pixels[sy * row..(sy + 1) * row]);
                }
            }
            // One changed pixel in the moving area must stay a literal.
            moved[21 * row + 19] ^= 17;
            let encoded = encode_shift(&moved, w, h, Some(&base), Some(dy), None).unwrap();
            // The one dirty strip is 512 bytes of random BGRA by itself.
            assert!(encoded.len() < STRIP * 2);
            assert_eq!(decode(&encoded, w, h, Some(&base)).unwrap(), moved);
            // A bad motion estimate may cost bytes, never change the picture.
            let wrong = encode_shift(&moved, w, h, Some(&base), Some(-dy), None).unwrap();
            assert!(encoded.len() * 16 < wrong.len());
            assert_eq!(decode(&wrong, w, h, Some(&base)).unwrap(), moved);
        }
        for dy in [-1i16, h as i16, i16::MAX] {
            let mut raw = vec![COPY_ROW];
            raw.put_i16(dy);
            raw.resize(2 * h as usize + 2, KEEP);
            let mut bytes = Vec::new();
            bytes.put_u32(base.id);
            bytes.put_u32(raw.len() as u32);
            bytes.extend(zstd::bulk::compress(&raw, 1).unwrap());
            assert!(decode(&bytes, w, h, Some(&base)).is_err());
        }
    }
    #[test]
    fn incomplete_or_oversized_runs_cannot_publish_an_image() {
        for mode in [KEEP, INDEX, BGR, BGRA, FILL, COPY_ROW, 127] {
            let raw = vec![mode; 16];
            let mut bytes = Vec::new();
            bytes.put_u32(0);
            bytes.put_u32(raw.len() as u32);
            bytes.extend(zstd::bulk::compress(&raw, 1).unwrap());
            assert!(decode(&bytes, 16, 16, None).is_err());
            bytes[4..8].copy_from_slice(&u32::MAX.to_be_bytes());
            assert!(decode(&bytes, 16, 16, None).is_err());
        }
    }
}
