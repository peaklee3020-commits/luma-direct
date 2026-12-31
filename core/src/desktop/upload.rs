//! Reuse one decoded desktop surface at the native display boundary.
use super::{Base, Desktop};
use bytes::Bytes;
use std::sync::atomic::{AtomicU64, Ordering::Relaxed};

// Renderer hint only. These identifiers never cross the network. Reusing
// the peer's snapshot number could leave stale pixels after a reconnect,
// a change of displays, or an out-of-order background snapshot.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Upload {
    pub base: u64,
    pub current: u64,
    pub left: u32,
    pub top: u32,
    pub right: u32,
    pub bottom: u32,
}
impl Upload {
    pub(super) fn span(&mut self, x: usize, y: usize, width: usize) {
        let (x, y, right) = (x as u32, y as u32, (x + width) as u32);
        if self.right == 0 {
            self.left = x;
            self.top = y;
        }
        self.left = self.left.min(x);
        self.right = self.right.max(right);
        self.bottom = y + 1; // spans have already been checked in row order
    }
}
pub(super) fn next_snapshot() -> u64 {
    static NEXT: AtomicU64 = AtomicU64::new(1);
    NEXT.fetch_add(1, Relaxed)
}

impl Desktop {
    pub(crate) fn recycle(&self, pixels: Bytes, area: Upload) {
        // ld_release can race a queued frame, the active reference or a
        // predictor. Only the exclusive owner may recycle an allocation.
        if area.current == 0 || pixels.len() < 256 * 1024 {
            return;
        }
        if let Ok(exclusive) = pixels.try_into_mut() {
            let mut rx = self.receive.lock().unwrap();
            if rx
                .active
                .as_ref()
                .is_some_and(|b| b.pixels.len() == exclusive.len())
                && (rx.spare.is_none() || area.current == rx.snapshot)
            {
                rx.spare = Some((area, exclusive.into()));
            }
        }
    }
}

// An empty vector has capacity only. A non-empty vector is already an
// exact copy of the requested base, ready for in-place sparse updates.
pub(super) fn surface(spare: Option<(Upload, Vec<u8>)>, base: &Base, snapshot: u64) -> Vec<u8> {
    let len = base.pixels.len();
    let Some((area, mut bytes)) = spare.filter(|(_, v)| v.len() == len) else {
        return Vec::with_capacity(len);
    };
    if area.current != snapshot || snapshot == 0 {
        bytes.clear();
        return bytes;
    }
    if area.base == area.current && area.right != 0 {
        // Undo the old transient change (e.g. a caret that moved). A new
        // snapshot or a large old rectangle is cheaper to rebuild linearly.
        let stride = base.w as usize * 4;
        let width = (area.right - area.left) as usize * 4;
        let height = (area.bottom - area.top) as usize;
        if width * height > len / 2 {
            bytes.clear();
            return bytes;
        }
        for y in area.top..area.bottom {
            let start = y as usize * stride + area.left as usize * 4;
            bytes[start..start + width].copy_from_slice(&base.pixels[start..start + width]);
        }
    }
    bytes
}
