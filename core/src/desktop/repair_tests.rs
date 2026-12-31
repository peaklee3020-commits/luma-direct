use super::*;

fn peers() -> (Desktop, Desktop) {
    let tx = Desktop::default();
    let rx = Desktop::default();
    for end in [&tx, &rx] {
        end.set_compact(true);
        end.set_indexed(true);
    }
    (tx, rx)
}
fn shade(pixels: &mut [u8], mut seed: u32) {
    for p in pixels.as_chunks_mut::<4>().0 {
        seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
        let c = (seed >> 24) as u8;
        p.copy_from_slice(&[c, c, c, 255]);
    }
}

#[test]
fn sparse_horizontal_motion_fits_the_original_v7_row_format() {
    let (tx, rx) = peers();
    let (w, h) = (2562, 720);
    let row = w as usize * 4;
    let stride = row + 24;
    let draw = |offset: usize| {
        let mut pixels = vec![13; stride * h as usize];
        for line in pixels.chunks_exact_mut(stride).skip(32).take(320) {
            for x in (0..1088).step_by(64) {
                let start = (x + offset) * 4;
                line[start..start + 16].fill(211);
            }
            // Also exercise a partial rightmost block with a padded stride.
            line[row - 4..row].fill(offset as u8);
        }
        pixels
    };
    let key = tx.first(w, h, stride, &draw(0), MAX_FIRST).unwrap();
    let original = rx.decode_first(w, h, key.into()).unwrap();
    let base = Base {
        id: 1,
        w,
        h,
        pixels: original,
    };
    let next = draw(24);
    assert!(row_commands::<BLOCK>(&base, &next, stride, [None; 2], true).is_none());
    // Neither v6, dense motion, a tight link nor a second shift search
    // can turn on a finer pass merely because the coarse one failed.
    let indexed = |sparse| Encoding::Indexed {
        dictionary: None,
        sparse,
    };
    for (encoding, budget, shifts) in [
        (Encoding::Compact, MAX_PATCH, [None; 2]),
        (indexed(false), MAX_PATCH, [None; 2]),
        (indexed(true), 24000, [None; 2]),
        (indexed(true), MAX_PATCH, [None, Some(1)]),
    ] {
        assert!(encode_rows(&base, &next, stride, budget, shifts, encoding).is_none());
    }
    for offset in [24, 48, 24] {
        let pixels = draw(offset);
        let packet = tx.prepare(w, h, stride, &pixels, 32768, |_| false).unwrap();
        assert!(packet.len() <= 32768);
        assert_ne!(
            u32::from_be_bytes(packet[4..8].try_into().unwrap()),
            repair::FLAG
        );
        let result = rx.decode(w, h, packet.into()).unwrap().unwrap();
        for (actual, expected) in result.chunks_exact(row).zip(pixels.chunks_exact(stride)) {
            assert!(actual == &expected[..row]);
        }
    }
}

#[test]
fn page_change_while_the_opening_picture_is_on_the_wire_needs_no_video_key() {
    let (tx, rx) = peers();
    let (w, h) = (2560, 256);
    let row = w as usize * 4;
    let stride = row + 64;
    let mut pixels = vec![23; stride * h as usize];
    for (y, line) in pixels.chunks_exact_mut(stride).enumerate() {
        shade(&mut line[..row / 2], y as u32);
    }
    let key = tx.first(w, h, stride, &pixels, MAX_FIRST).unwrap();
    let original = rx.decode_first(w, h, key.clone().into()).unwrap();
    // A different page filled the foreground while the viewer was starting.
    for (y, line) in pixels.chunks_exact_mut(stride).enumerate() {
        shade(&mut line[..row / 2], y as u32 + 600);
    }
    let packet = tx
        .prepare(w, h, stride, &pixels, 24000, |_| false)
        .expect("one ordered repaint, not a lossy fallback");
    assert!(packet.len() > 24000 && packet.len() <= 640 * 1024);
    assert!(packet[4] & 0x80 != 0);
    let id = u32::from_be_bytes(key[..4].try_into().unwrap());
    assert_eq!(rx.reference(id, w, h).unwrap().pixels, original);
    let mut damaged = packet.clone();
    damaged.pop();
    assert!(rx.decode(w, h, damaged.into()).is_err());
    assert!(rx.decode(w, h, packet[..12].to_vec().into()).is_err());
    assert_eq!(rx.reference(id, w, h).unwrap().pixels, original);
    let image = rx.decode(w, h, packet.clone().into()).unwrap().unwrap();
    for (a, b) in image.chunks_exact(row).zip(pixels.chunks_exact(stride)) {
        assert!(a == &b[..row]);
    }
    assert!(rx.decode(w, h, packet.into()).unwrap().is_none());
    let same = tx.prepare(w, h, stride, &pixels, 24000, |_| false).unwrap();
    assert_eq!(same.len(), 8);
    assert_eq!(rx.decode(w, h, same.into()).unwrap().unwrap(), image);
    tx.reset();
    rx.reset();
    assert_eq!(tx.capture.lock().unwrap().serial, id + 1);
}

#[test]
fn previously_seen_antialiased_pixels_fit_a_small_packet_after_advances() {
    let (tx, rx) = peers();
    let (w, h) = (2560, 128);
    let row = w as usize * 4;
    let mut pixels = vec![0; row * h as usize];
    for (i, line) in pixels.chunks_exact_mut(row).enumerate() {
        shade(&mut line[..row / 2], i as u32 + 2087);
    }
    let key = tx.first(w, h, row, &pixels, MAX_FIRST).unwrap();
    let original = rx.decode_first(w, h, key.into()).unwrap();
    for i in 0..8 {
        // Reuse edge colours from a different row. The sparse motion detector
        // has no scrolling pane to copy. A plain index still needs 7.5 KiB.
        let y = 32 + i * 7;
        for j in 0..6 {
            let dst = (y + j) * row;
            let from = (j * 3 + i) * row;
            pixels[dst..dst + row / 2].copy_from_slice(&original[from..from + row / 2]);
        }
        let packet = tx
            .prepare(w, h, row, &pixels, 3300, |_| false)
            .expect("repeated pixels should use the shared dictionary");
        assert!(packet.len() <= 3300);
        let result = rx.decode(w, h, packet.into()).unwrap().unwrap();
        assert!(result == pixels);
    }
    tx.reset();
    rx.reset();
    let mut another = pixels.clone();
    another.fill(57);
    let key = tx.first(w, h, row, &another, MAX_FIRST).unwrap();
    assert_eq!(rx.decode_first(w, h, key.into()).unwrap(), another);
}

#[test]
fn a_busy_encoder_or_unnegotiated_peer_cannot_advance_a_repair() {
    let (tx, rx) = peers();
    let (w, h) = (2560u32, 208u32);
    let row = w as usize * 4;
    let mut screen = vec![0; row * h as usize];
    let first = tx.first(w, h, row, &screen, MAX_FIRST).unwrap();
    let legacy = Desktop::default();
    legacy.set_compact(true);
    let base = Base {
        id: 1,
        w,
        h,
        pixels: screen.clone().into(),
    };
    let original = rx.decode_first(w, h, first.into()).unwrap();
    legacy.store(base);
    for (y, line) in screen.chunks_exact_mut(row).enumerate() {
        shade(&mut line[..row / 2], 55 + y as u32);
    }
    assert!(tx
        .prepare_ordered((w, h), row, &screen, 24000, |_, _| false, || false)
        .is_none());
    assert!(tx.current(1));
    let packet = tx.prepare(w, h, row, &screen, 24000, |_| false).unwrap();
    assert!(legacy.decode(w, h, packet.clone().into()).is_err());
    for tag in [
        repair::FLAG | DICTIONARY,
        DICTIONARY,
        repair::FLAG | RELATIVE,
        repair::FLAG | 9,
    ] {
        let mut invalid = packet.clone();
        invalid[4..8].copy_from_slice(&tag.to_be_bytes());
        assert!(rx.decode(w, h, invalid.into()).is_err());
    }
    let mut wrong = packet.clone();
    wrong[8..12].copy_from_slice(&1234u32.to_be_bytes());
    assert!(rx.decode(w, h, wrong.into()).is_err());
    assert!(rx.reference(1, w, h).unwrap().pixels == original);
    assert!(rx.decode(w, h, packet.into()).unwrap().unwrap() == screen);
}
