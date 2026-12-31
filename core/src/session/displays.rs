//! Per-session display directories. Only a local capture owner may publish
//! identifiers. Selection does not grant control, change the host policy or
//! create a display. No device names, passwords or coordinates cross this API.
use super::*;
use bytes::BufMut;
use std::sync::{
    atomic::Ordering::{AcqRel, Acquire, Release},
    Mutex,
};

const COUNT: usize = 16;
const MAIN: u32 = 1;
const VIRTUAL: u32 = 2;
const NEEDS_DRIVER: u32 = 4;
const UNAVAILABLE: u32 = 8;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct Display {
    pub id: u32,
    pub width: u32,
    pub height: u32,
    pub flags: u32,
}
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct DisplayList {
    pub count: u32,
    pub active: u32,
    pub pending: u32,
    pub displays: [Display; COUNT],
}

impl DisplayList {
    fn rows(&self) -> &[Display] {
        &self.displays[..self.count as usize]
    }
    fn contains(&self, id: u32) -> bool {
        self.rows().iter().any(|d| d.id == id)
    }
    fn screen(&self) -> Option<(u32, u32, u32)> {
        self.rows()
            .iter()
            .find(|d| d.id == self.active)
            .map(|d| (d.id, d.width, d.height))
    }
    fn valid(&self) -> bool {
        if !(1..=COUNT as u32).contains(&self.count) || !self.contains(self.active) {
            return false;
        }
        let mut main = false;
        self.rows().iter().enumerate().all(|(n, d)| {
            d.id != 0
                && (16..=65535).contains(&d.width)
                && (16..=65535).contains(&d.height)
                && d.flags & !(MAIN | VIRTUAL | NEEDS_DRIVER | UNAVAILABLE) == 0
                && (d.flags & MAIN == 0 || !std::mem::replace(&mut main, true))
                && !self.displays[..n].iter().any(|prev| prev.id == d.id)
        })
    }
    // Wire values use big endian for native and browser viewers alike.
    fn wire(&self, revision: u32) -> Bytes {
        let mut b = packet(DISPLAY_LIST, 12 + self.rows().len() * 16);
        b.put_u32(revision);
        b.put_u32(self.active);
        b.put_u32(self.count);
        for d in self.rows() {
            b.put_u32(d.id);
            b.put_u32(d.width);
            b.put_u32(d.height);
            b.put_u32(d.flags);
        }
        b.freeze()
    }
    fn decode(mut b: Bytes) -> Result<(u32, Self)> {
        ensure!(b.len() >= 12, "屏幕列表长度错误");
        let revision = b.get_u32();
        let mut list = Self {
            active: b.get_u32(),
            count: b.get_u32(),
            ..Default::default()
        };
        ensure!(
            revision != 0 && list.count <= COUNT as u32 && b.len() == list.count as usize * 16,
            "屏幕列表格式错误"
        );
        for d in &mut list.displays[..list.count as usize] {
            *d = Display {
                id: b.get_u32(),
                width: b.get_u32(),
                height: b.get_u32(),
                flags: b.get_u32(),
            };
        }
        ensure!(list.valid(), "屏幕信息无效");
        Ok((revision, list))
    }
}

// The existing ordered WebRTC data channel already provides a message
// boundary. Keep its distinct four-byte marker instead of the stream length.
pub(super) fn web_directory(packet: &[u8]) -> Vec<u8> {
    let mut payload = Vec::with_capacity(packet.len() - PREFIX + 4);
    payload.extend_from_slice(b"LDS1");
    payload.extend_from_slice(&packet[PREFIX..]);
    payload
}

#[derive(Default)]
struct Directory {
    list: DisplayList,
    // Host: one request may be in flight. Viewer: a new source becomes
    // visible only with the first real key frame in the native playback loop.
    taken: bool,
    staged: Option<(u32, DisplayList)>,
    awaiting_snapshot: bool,
    resend: bool,
}
#[derive(Default)]
pub(super) struct Displays {
    pub(super) enabled: AtomicBool,
    current: Mutex<Directory>,
    revision: AtomicU32,
    // Both sides drop input while a source change is being applied. The
    // producer can proceed once the host publishes the actual source.
    pub(super) blocked: AtomicBool,
    pub(super) switching: AtomicBool,
    deferred_reset: AtomicBool,
}

fn reset() -> Input {
    Input {
        kind: RESET,
        x: 0,
        y: 0,
    }
}

impl Session {
    pub fn supports_displays(&self) -> bool {
        self.displays.enabled.load(Acquire)
            && !self.done.load(Relaxed)
            && (self.active.load(Relaxed) || self.recovering.load(Relaxed))
    }
    pub fn displays(&self) -> DisplayList {
        if !self.supports_displays() {
            return DisplayList::default();
        }
        self.displays.current.lock().unwrap().list
    }
    pub fn display_revision(&self) -> u32 {
        self.displays.revision.load(Acquire)
    }
    // Announcements use the same ordered queue as video. They must not
    // overtake a same-sized old-screen IDR, nor consume a frame credit.
    // Two encoded frames and one directory slot are allowed. During a burst
    // of hotplug events only the last unsent snapshot needs to survive.
    fn queue_directory(&self, d: &mut Directory) {
        d.resend = self
            .video
            .try_send(d.list.wire(self.display_revision()))
            .is_err();
    }
    pub(super) fn flush_directory(&self) {
        if self.displays.enabled.load(Relaxed) {
            let mut d = self.displays.current.lock().unwrap();
            if d.resend {
                self.queue_directory(&mut d);
            }
        }
    }
    fn stop_old_input(&self) {
        self.displays.blocked.store(true, Release);
        if self.host {
            if self.flags.load(Relaxed) & VIEW_ONLY == 0
                && self.media_tx.try_send(Media::Input(reset())).is_err()
            {
                // A full queue is deliberately not a reason to delay capture
                // or to miss the release of a held key or mouse button.
                self.displays.deferred_reset.store(true, Release);
            }
        } else {
            let mut keyboard = self.keyboard.lock().unwrap();
            keyboard.reset();
            self.keys.discard_unsent();
            self.files.observe(reset());
            self.clipboard.cancel_paste();
        }
    }
    pub(crate) fn deferred_display_reset(&self) -> bool {
        self.displays.deferred_reset.swap(false, AcqRel)
    }
    pub(crate) fn awaiting_display(&self) -> bool {
        self.displays.blocked.load(Acquire)
    }
    pub(crate) fn accepts_display_input(&self, rev: u32) -> bool {
        rev == self.display_revision() && !self.displays.blocked.load(Acquire)
    }
    pub fn publish_displays(&self, mut list: DisplayList) -> bool {
        if !self.host || !self.supports_displays() || !list.valid() {
            return false;
        }
        list.pending = 0;
        list.displays[list.count as usize..].fill(Display::default());
        let mut d = self.displays.current.lock().unwrap();
        let before = d.list;
        let changed = before.screen() != list.screen();
        let resolved = d.taken || (before.pending != 0 && !list.contains(before.pending));
        if !resolved && !changed {
            list.pending = before.pending;
        }
        if !resolved && list == before {
            return true;
        }
        if changed || resolved {
            if !self.displays.blocked.swap(true, AcqRel) && before.count != 0 {
                self.stop_old_input();
            }
            self.displays
                .revision
                .store(self.display_revision().wrapping_add(1).max(1), Release);
            self.still.advance(0);
            self.still.rgb.reset();
            self.wait_key.store(true, Relaxed);
            self.key_needed.store(true, Relaxed);
            d.taken = false;
        }
        d.list = list;
        self.queue_directory(&mut d);
        self.displays.switching.store(list.pending != 0, Release);
        true
    }
    pub fn take_display(&self) -> u32 {
        if !self.host || !self.supports_displays() || !self.displays.switching.load(Acquire) {
            return 0;
        }
        let mut d = self.displays.current.lock().unwrap();
        if d.taken || d.list.pending == 0 {
            return 0;
        }
        d.taken = true;
        d.list.pending
    }
    // Only a published local ID can change capture. An invalid or delayed
    // command cannot mutate the list or promote a viewer to controller.
    pub(super) fn request_display(&self, rev: u32, id: u32) -> bool {
        if !self.host || !self.active.load(Relaxed) || !self.supports_displays() {
            return false;
        }
        let mut d = self.displays.current.lock().unwrap();
        if rev != self.display_revision()
            || d.list.pending != 0
            || id == d.list.active
            || !d.list.contains(id)
        {
            return false;
        }
        self.stop_old_input();
        d.list.pending = id;
        self.displays.switching.store(true, Release);
        true
    }
    // Only the negotiated, authorized browser path invokes this handler.
    // Return true if capture will switch and local input must be released.
    pub(super) fn web_display_command(&self, packet: &[u8]) -> bool {
        if !self.host || !self.supports_displays() {
            return false;
        }
        if packet.len() == 12 && packet.starts_with(b"LDC1") {
            let mut data = &packet[4..];
            return self.request_display(data.get_u32(), data.get_u32());
        }
        if packet.len() == 8 && packet.starts_with(b"LDA1") {
            self.confirm_display((&packet[4..]).get_u32());
        }
        false
    }
    pub(super) fn confirm_display(&self, revision: u32) {
        if !self.host || revision == 0 {
            return;
        }
        let d = self.displays.current.lock().unwrap();
        if d.list.pending == 0 && revision == self.display_revision() {
            self.displays.blocked.store(false, Release);
        }
    }
    pub fn select_display(&self, id: u32) -> bool {
        if self.host || !self.active.load(Relaxed) || !self.supports_displays() {
            return false;
        }
        let mut d = self.displays.current.lock().unwrap();
        if id == 0 || !d.list.contains(id) {
            return false;
        }
        if d.list.pending != 0 {
            return d.list.pending == id;
        }
        if id == d.list.active {
            return true;
        }
        self.stop_old_input();
        d.list.pending = id;
        let mut msg = packet(DISPLAY_SELECT, 8);
        msg.put_u32(self.display_revision());
        msg.put_u32(id);
        if self.ctrl.try_send(msg.freeze()).is_err() {
            d.list.pending = 0;
            self.displays.blocked.store(false, Release);
            return false;
        }
        self.still.rgb.cancel_prediction();
        true
    }
    // Returns true when the following picture must start a new reference chain.
    pub(super) fn incoming_displays(&self, bytes: Bytes) -> Result<bool> {
        ensure!(!self.host && self.supports_displays(), "未协商屏幕列表");
        let (revision, mut list) = DisplayList::decode(bytes)?;
        let mut d = self.displays.current.lock().unwrap();
        let resumed_switch = std::mem::take(&mut d.awaiting_snapshot);
        if let Some((previous, staged)) = d.staged.as_mut() {
            if *previous == revision {
                ensure!(staged.screen() == list.screen(), "屏幕更新顺序无效");
                *staged = list;
                return Ok(false);
            }
        } else if !resumed_switch && self.display_revision() == revision {
            ensure!(d.list.screen() == list.screen(), "屏幕更新顺序无效");
            if list.contains(d.list.pending) {
                list.pending = d.list.pending;
            } else if d.list.pending != 0 {
                self.displays.blocked.store(false, Release);
            }
            d.list = list;
            if d.list.pending == 0 {
                // An interrupted transport may have lost the last ACK after
                // native playback committed the screen. Confirm idempotently.
                self.control(small(DISPLAY_ACK, revision));
            }
            return Ok(false);
        }
        self.stop_old_input();
        d.list.pending = list.active;
        d.staged = Some((revision, list));
        self.still.advance(0);
        self.still.rgb.reset();
        Ok(true)
    }
    pub(super) fn display_key(&self) -> Option<u32> {
        if !self.displays.blocked.load(Acquire) {
            return None;
        }
        let d = self.displays.current.lock().unwrap();
        d.staged.as_ref().map(|(r, _)| *r)
    }
    pub(crate) fn enter_display(&self, revision: u32) -> bool {
        let mut d = self.displays.current.lock().unwrap();
        let Some((pending, list)) = d.staged else {
            return self.accepts_display_input(revision);
        };
        if pending != revision || !self.active.load(Relaxed) {
            return false;
        }
        d.list = list;
        d.staged = None;
        self.displays.revision.store(revision, Release);
        self.control(small(DISPLAY_ACK, revision));
        self.displays.blocked.store(false, Release);
        true
    }
    pub(super) fn resume_displays(&self) {
        if !self.displays.enabled.load(Relaxed) {
            return;
        }
        let mut d = self.displays.current.lock().unwrap();
        if self.host && d.list.count != 0 {
            // Preserve the current source. A request already handed to the
            // capture owner may still complete during the outage.
            if !d.taken {
                d.list.pending = 0;
                self.displays.switching.store(false, Release);
                self.queue_directory(&mut d);
            }
        } else if !self.host {
            // Do not re-enable control merely because a socket returned.
            // If the command never reached capture, the original screen's
            // fresh snapshot and IDR also constitute a valid refusal.
            d.staged = None;
            d.awaiting_snapshot = self.awaiting_display();
        }
    }
}

#[cfg(test)]
mod tests;
