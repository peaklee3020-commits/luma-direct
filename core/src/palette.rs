//! A packet-local table for repeated antialiasing colours. The index only
//! selects a candidate. A miss always carries the full BGRA value.
use anyhow::{ensure, Result};
use bytes::Buf;

const LITERAL: u8 = 245;
type Pixel = [u8; 4];
#[derive(Clone)]
pub struct Palette([Pixel; 256]);

impl Default for Palette {
    fn default() -> Self {
        Self(std::array::from_fn(|i| [i as u8, i as u8, i as u8, 255]))
    }
}
fn key(p: Pixel) -> u8 {
    p[0].max(p[1]).max(p[2])
}
impl Palette {
    pub fn write(&mut self, pixels: &[u8], out: &mut Vec<u8>) {
        let (pixels, rest) = pixels.as_chunks::<4>();
        debug_assert!(rest.is_empty());
        for &p in pixels {
            let index = key(p);
            let entry = &mut self.0[index as usize];
            if index != LITERAL && *entry == p {
                out.push(index);
            } else {
                *entry = p;
                out.push(LITERAL);
                out.extend_from_slice(&p);
            }
        }
    }
    pub fn read(&mut self, data: &mut &[u8], dest: &mut [u8]) -> Result<()> {
        let (pixels, rest) = dest.as_chunks_mut::<4>();
        ensure!(
            rest.is_empty() && data.len() >= pixels.len(),
            "原色索引数据不足"
        );
        for p in pixels {
            let Some((&index, tail)) = data.split_first() else {
                anyhow::bail!("原色索引不完整")
            };
            *data = tail;
            if index == LITERAL {
                ensure!(data.len() >= 4, "原色像素不完整");
                data.copy_to_slice(p);
                self.0[key(*p) as usize] = *p;
            } else {
                *p = self.0[index as usize];
            }
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn literal_slot_collisions_alpha_and_all_truncations() {
        let mut pixels = Vec::new();
        for i in 0..=255 {
            for p in [
                [i, i, i, 255],
                [0, i, i, 0],
                [0, i, i, 0],
                [i, 0, 0, 127],
                [i, 0, 0, 127],
                [i, i, i, 255],
            ] {
                pixels.extend_from_slice(&p);
            }
        }
        let mut encoded = Vec::new();
        Palette::default().write(&pixels, &mut encoded);
        let mut out = vec![0; pixels.len()];
        for length in 0..encoded.len() {
            assert!(Palette::default()
                .read(&mut &encoded[..length], &mut out)
                .is_err());
        }
        let mut data = encoded.as_slice();
        Palette::default().read(&mut data, &mut out).unwrap();
        assert!(data.is_empty());
        assert_eq!(out, pixels);
    }
}
