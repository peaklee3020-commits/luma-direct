//! A dictionary made only from a lossless reference already shared by the
//! two peers. This is raw dictionary content. Nothing is trained, persisted
//! or exchanged across sessions. A small palette miss always carries BGRA.
use super::Base;
use crate::palette::Palette;

pub(super) type Encoder = zstd::dict::EncoderDictionary<'static>;
pub(super) type Decoder = zstd::dict::DecoderDictionary<'static>;
const MAX_BYTES: usize = 3 * 1024 * 1024;

// Visit identical tightly-packed BGRA on both sides. Omit plain fills and
// blocks dominated by literal colours, keeping space for antialiased strokes.
// The constant prefix prevents pixel values being parsed as a Zstd header.
fn samples(base: &Base) -> Vec<u8> {
    let mut out = Vec::with_capacity(base.pixels.len().min(256 * 1024));
    out.extend_from_slice(b"Luma RGB 7");
    let mut colors = Palette::default();
    for block in base.pixels.chunks(128 * 4) {
        if block[4..] == block[..block.len() - 4] {
            continue;
        }
        let start = out.len();
        colors.write(block, &mut out);
        if out.len() - start > block.len() / 2 {
            out.truncate(start);
        } else if out.len() >= MAX_BYTES {
            out.truncate(MAX_BYTES);
            break;
        }
    }
    out
}

pub(super) fn encoder(base: &Base) -> Encoder {
    Encoder::copy(&samples(base), 7)
}
pub(super) fn decoder(base: &Base) -> Decoder {
    Decoder::copy(&samples(base))
}
