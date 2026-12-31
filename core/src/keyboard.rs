//! Viewer-side translation for shortcuts. Only events delivered to the
//! focused viewer participate. No global key hooks or local key history.
use crate::protocol::{Input, IME, RESET};
pub(crate) const SWITCH_APP: u32 = 8;
pub(crate) const RAW_KEY: u32 = 9;
const KEY: u32 = 5;
const MAC: u32 = 1;
const WINDOWS: u32 = 2;
const CTRL: u8 = 1;
const SHIFT: u8 = 2;
const ALT: u8 = 4;
const GUI: u8 = 8;
const TAB: i32 = 43;
const SPACE: i32 = 44;
const LEFT: i32 = 80;
const RIGHT: i32 = 79;
const HOME: i32 = 74;
const END_KEY: i32 = 77;
const UP: i32 = 82;
const DOWN: i32 = 81;
const V: i32 = 25;

fn key(usage: i32, down: bool) -> Input {
    Input {
        kind: KEY,
        x: usage,
        y: i32::from(down),
    }
}

#[derive(Copy, Clone)]
pub(crate) struct Options {
    pub source: u32,
    pub target: u32,
    pub map: bool,
    pub modern: bool,
    /// A native macOS Move Here selection, never set for text or web input.
    pub move_files: bool,
}

// A single non-modifier tap in the destination layout. The constructor
// checks full-width wire values before narrowing the four modifier bits.
pub(crate) struct TargetTap {
    usage: i32,
    modifiers: u8,
}
impl TargetTap {
    pub(crate) fn new(usage: i32, modifiers: i32) -> Option<Self> {
        if usage >= 224 || !key(usage, true).valid() || !(0..=15).contains(&modifiers) {
            return None;
        }
        Some(Self {
            usage,
            modifiers: modifiers as u8,
        })
    }
}

const BUTTON: u32 = 3;
pub(crate) const RAW_BUTTON: u32 = 10;
pub(crate) const RAW_WHEEL: u32 = 11;

pub(crate) fn valid_viewer_input(i: Input) -> bool {
    match i.kind {
        SWITCH_APP => i.x == 0 && i.y == 0,
        RAW_KEY => Input { kind: KEY, ..i }.valid(),
        RAW_BUTTON => Input { kind: BUTTON, ..i }.valid(),
        RAW_WHEEL => Input { kind: 4, ..i }.valid(),
        _ => i.valid(),
    }
}

fn folded(mask: u8) -> u8 {
    (mask | (mask >> 4)) & 15
}

fn mapped_modifiers(mask: u8, o: Options) -> u8 {
    if !o.map || o.target == o.source {
        return mask;
    }
    let mut target = 0u8;
    for i in 0..8 {
        if mask & (1 << i) != 0 {
            let usage = key(224 + i, true).remap(o.source, o.target, true).x;
            target |= 1 << (usage - 224);
        }
    }
    target
}

// Preserve the handedness of Shift and of the modifier being translated.
// When a shortcut requires an additional modifier, the left key is used.
fn sided(want: u8, source: u8) -> u8 {
    let mut result = 0;
    for bit in [CTRL, SHIFT, ALT, GUI] {
        if want & bit == 0 {
            continue;
        }
        let same = source & (bit | bit << 4);
        if same != 0 {
            result |= same;
        } else if bit != SHIFT && source & 13 == 0 && source & 0xd0 != 0 {
            result |= bit << 4;
        } else {
            result |= bit;
        }
    }
    result
}

// Zero as the destination usage denotes the input-source action.
fn shortcut(usage: i32, physical: u8, o: Options) -> (i32, u8) {
    let normal = (usage, mapped_modifiers(physical, o));
    if !o.map || o.source == o.target {
        return normal;
    }
    let m = folded(physical);
    let shift = m & SHIFT;
    let pattern = (m & !SHIFT, usage);
    let (code, want) = if o.source == WINDOWS {
        match pattern {
            // Win+Space switches IME. Ctrl+Space keeps the regular
            // Ctrl -> Command mapping for the Mac's Spotlight shortcut.
            (GUI, SPACE) if shift == 0 => (0, 0),
            (0, 144 | 145) if shift == 0 => (0, 0),
            (CTRL, 28) if shift == 0 => (29, GUI | SHIFT), // redo
            (CTRL, 73) if shift == 0 => (6, GUI),          // Ctrl+Insert
            (0, 73) if shift != 0 => (V, GUI),             // Shift+Insert
            (CTRL, LEFT | RIGHT | UP | DOWN | 42 | 76) => (usage, ALT | shift),
            (CTRL, HOME) => (UP, GUI | shift),
            (CTRL, END_KEY) => (DOWN, GUI | shift),
            (0, HOME) => (LEFT, GUI | shift),
            (0, END_KEY) => (RIGHT, GUI | shift),
            (ALT, TAB) => (TAB, GUI | shift),
            (ALT, 61) if shift == 0 => (20, GUI), // Alt+F4
            (ALT, LEFT | RIGHT) if shift == 0 => (if usage == LEFT { 47 } else { 48 }, GUI),
            (CTRL, TAB) => (TAB, CTRL | shift),
            (CTRL, 75 | 78) if shift == 0 => (TAB, if usage == 75 { CTRL | SHIFT } else { CTRL }),
            (0, 70) if shift == 0 => (32, GUI | SHIFT),
            (GUI, 22) if shift != 0 => (33, GUI | SHIFT),
            _ => return normal,
        }
    } else {
        match pattern {
            (mask, V) if o.move_files && mask == GUI | ALT && shift == 0 => (V, CTRL),
            (CTRL, SPACE) if shift == 0 => (0, 0),
            (0, 144 | 145) if shift == 0 => (0, 0),
            (GUI, 29) if shift != 0 => (28, CTRL),
            (ALT, LEFT | RIGHT | UP | DOWN | 42 | 76) => (usage, CTRL | shift),
            (GUI, LEFT) => (HOME, shift),
            (GUI, RIGHT) => (END_KEY, shift),
            (GUI, UP) => (HOME, CTRL | shift),
            (GUI, DOWN) => (END_KEY, CTRL | shift),
            (GUI, TAB) => (TAB, ALT | shift),
            (GUI, 20) if shift == 0 => (61, ALT),
            (GUI, 47 | 48) if shift == 0 => (if usage == 47 { LEFT } else { RIGHT }, ALT),
            (GUI, 47 | 48) => (TAB, if usage == 47 { CTRL | SHIFT } else { CTRL }),
            (mask, LEFT | RIGHT) if mask == GUI | ALT && shift == 0 => {
                (TAB, if usage == LEFT { CTRL | SHIFT } else { CTRL })
            }
            (CTRL, TAB) => (TAB, CTRL | shift),
            (GUI, 32) if shift != 0 => (70, 0),
            (GUI, 33) if shift != 0 => (22, GUI | SHIFT),
            _ => return normal,
        }
    };
    (code, sided(want, physical))
}

#[derive(Default, Clone, Copy)]
struct Binding {
    // 0 is up. -1 is a consumed gesture, such as an IME action.
    key: i32,
    physical: u8,
    modifiers: u8,
    order: u32,
}
pub(crate) struct Keyboard {
    physical: u8,
    sent: u8,
    deferred_tap: u8,
    ignore_up: u8,
    buttons: u8,
    secondary: bool,
    back_forward: u8,
    binding: [Binding; 224],
    serial: u32,
}
impl Default for Keyboard {
    fn default() -> Self {
        Self {
            physical: 0,
            sent: 0,
            deferred_tap: 0,
            ignore_up: 0,
            buttons: 0,
            secondary: false,
            back_forward: 0,
            binding: [Binding::default(); 224],
            serial: 0,
        }
    }
}

impl Keyboard {
    fn sync(&mut self, want: u8, out: &mut impl FnMut(Input)) {
        // Release first. Transient Ctrl+Alt or Cmd+Option combinations
        // could otherwise change the meaning of an unrelated key.
        for down in [false, true] {
            for i in 0..8 {
                let bit = 1 << i;
                if (self.sent ^ want) & bit != 0 && (want & bit != 0) == down {
                    out(key(224 + i, down));
                }
            }
        }
        self.sent = want;
    }
    fn idle_mask(&self, o: Options) -> u8 {
        // Sending standalone Logo / Alt immediately can open Start or a
        // menu during an Option+Arrow or Control+Space conversion.
        let mut result = mapped_modifiers(self.physical, o);
        if o.source == MAC && o.target == WINDOWS && o.map {
            result &= !0xcc | self.sent;
        }
        result
    }
    fn restore(&mut self, o: Options, out: &mut impl FnMut(Input)) {
        let want = self
            .binding
            .iter()
            .filter(|b| b.key > 0 && b.physical == self.physical)
            .max_by_key(|b| b.order)
            .map(|b| b.modifiers)
            .unwrap_or_else(|| self.idle_mask(o));
        self.sync(want, out);
    }
    fn tap(&mut self, modifier: u8, usage: i32, out: &mut impl FnMut(Input)) {
        let previous = self.sent;
        self.sync(modifier, out);
        out(key(usage, true));
        out(key(usage, false));
        self.sync(previous, out);
    }
    pub(crate) fn target_tap(&mut self, tap: TargetTap, mut out: impl FnMut(Input)) {
        self.deferred_tap = 0;
        // A real key may already hold this usage via a translated binding.
        // Its repeat and release still belong to the physical keyboard.
        if self.binding[tap.usage as usize].key != 0
            || self.binding.iter().any(|b| b.key == tap.usage)
        {
            return;
        }
        // Reuse both sides of requested modifiers if already down. Use
        // the left side for new modifiers to avoid e.g. requesting AltGr.
        let held = self.sent & (tap.modifiers | tap.modifiers << 4);
        let want = held | (tap.modifiers & !folded(held));
        self.tap(want, tap.usage, &mut out);
    }
    fn ime(&mut self, o: Options, out: &mut impl FnMut(Input)) {
        if o.modern {
            let previous = self.sent;
            self.sync(0, out);
            out(Input {
                kind: IME,
                x: 0,
                y: 0,
            });
            self.sync(previous, out);
        } else {
            self.tap(if o.target == MAC { CTRL } else { GUI }, SPACE, out);
        }
    }
    fn modifier(&mut self, i: Input, o: Options, out: &mut impl FnMut(Input)) {
        let bit = 1u8 << (i.x - 224);
        let down = i.y != 0;
        if !down && self.physical & bit == 0 {
            // A peer may attach while a key is already held. Retain the
            // explicit release unless we just emitted an all-keys reset.
            if self.ignore_up & bit == 0 {
                out(i.remap(o.source, o.target, o.map));
            }
            return;
        }
        if down {
            if self.physical & bit != 0 {
                return;
            }
            self.ignore_up &= !bit;
            self.physical |= bit;
            self.deferred_tap = if self.physical == bit
                && o.map
                && o.source == MAC
                && o.target == WINDOWS
                && bit & 0x55 != 0
            {
                bit
            } else {
                0
            };
        } else {
            if self.deferred_tap == bit {
                self.sync(mapped_modifiers(self.physical, o), out);
            }
            self.deferred_tap = 0;
            self.physical &= !bit;
        }
        self.restore(o, out);
    }
    pub(crate) fn consumed_repeat(&self, input: Input) -> bool {
        input.kind == KEY
            && input.y != 0
            && matches!(input.x, V | 73)
            && self.binding[input.x as usize].key == -1
    }
    pub(crate) fn process(
        &mut self,
        mut i: Input,
        mut o: Options,
        mut out: impl FnMut(Input),
        paste: impl FnOnce() -> bool,
    ) {
        if i.kind == RESET {
            self.reset();
            out(i);
            return;
        }
        let raw = matches!(i.kind, RAW_KEY | RAW_BUTTON | RAW_WHEEL);
        if raw {
            o.map = false;
            i.kind = match i.kind {
                RAW_KEY => KEY,
                RAW_BUTTON => BUTTON,
                _ => 4,
            };
        }
        if i.kind == KEY && i.x >= 224 {
            self.modifier(i, o, &mut out);
            return;
        }
        if !matches!(i.kind, KEY | BUTTON | 4 | IME | SWITCH_APP) {
            out(i);
            return;
        }
        self.deferred_tap = 0;
        if i.kind == IME {
            self.ime(o, &mut out);
            return;
        }
        if i.kind == SWITCH_APP {
            let target = if o.target == MAC { GUI } else { ALT };
            self.tap(target | (folded(self.physical) & SHIFT), TAB, &mut out);
            return;
        }
        if i.kind == BUTTON {
            let b = 1u8 << i.x;
            if i.y != 0 {
                self.buttons |= b;
            } else {
                self.buttons &= !b;
            }
            if i.x == 1
                && (self.secondary
                    || (i.y != 0
                        && o.map
                        && o.source == MAC
                        && o.target == WINDOWS
                        && folded(self.physical) == CTRL))
            {
                self.secondary = i.y != 0;
                self.sync(0, &mut out);
                out(Input { x: 2, ..i });
                return;
            }
            if self.back_forward & b != 0 {
                if i.y == 0 {
                    self.back_forward &= !b;
                }
                return;
            }
            if o.map
                && o.source == WINDOWS
                && o.target == MAC
                && matches!(i.x, 4 | 5)
                && i.y != 0
                && self.physical == 0
            {
                self.back_forward |= b;
                self.tap(GUI, if i.x == 4 { 47 } else { 48 }, &mut out);
                return;
            }
        }
        if i.kind != KEY {
            self.sync(mapped_modifiers(self.physical, o), &mut out);
            out(i);
            return;
        }
        let index = i.x as usize;
        let binding = self.binding[index];
        if i.y == 0 {
            self.binding[index] = Binding::default();
            if binding.key > 0 {
                if !self.binding.iter().any(|b| b.key == binding.key) {
                    out(key(binding.key, false));
                }
                if !(binding.key == TAB
                    && self.physical == binding.physical
                    && ((o.source == MAC && folded(self.physical) & GUI != 0)
                        || (o.source == WINDOWS && folded(self.physical) & ALT != 0)))
                {
                    self.restore(o, &mut out);
                }
            }
            return;
        }
        if binding.key != 0 {
            if binding.key > 0 && self.physical == binding.physical {
                self.sync(binding.modifiers, &mut out);
                out(key(binding.key, true));
            }
            return;
        }
        let (usage, mask) = shortcut(i.x, self.physical, o);
        self.serial = self.serial.wrapping_add(1);
        self.binding[index] = Binding {
            key: -1,
            physical: self.physical,
            modifiers: mask,
            order: self.serial,
        };
        if usage == 0 {
            self.ime(o, &mut out);
            return;
        }
        if !raw && usage == V && folded(mask) == if o.target == MAC { GUI } else { CTRL } && paste()
        {
            return;
        }
        self.binding[index].key = usage;
        self.sync(mask, &mut out);
        out(key(usage, true));
    }
    pub(crate) fn paste(&mut self, o: Options, mut out: impl FnMut(Input)) -> bool {
        let primary = if o.target == MAC { GUI } else { CTRL };
        if o.move_files
            && o.source == MAC
            && o.target == WINDOWS
            && o.map
            && self.buttons == 0
            && !self.binding.iter().any(|b| b.key > 0)
            && folded(self.physical) & !(GUI | ALT) == 0
        {
            self.tap(CTRL, V, &mut out);
            return true;
        }
        if self.buttons != 0
            || self.binding.iter().any(|b| b.key > 0)
            || folded(self.sent) & !primary != 0
            || folded(mapped_modifiers(self.physical, o)) & !primary != 0
        {
            return false;
        }
        self.tap(
            if self.sent == 0 { primary } else { self.sent },
            V,
            &mut out,
        );
        true
    }
    pub(crate) fn reset(&mut self) {
        *self = Self {
            ignore_up: 0xff,
            ..Self::default()
        };
    }
    pub(crate) fn disconnected(&mut self) -> bool {
        let release = self.sent != 0 || self.buttons != 0 || self.binding.iter().any(|b| b.key > 0);
        let held = self.physical;
        let old = std::mem::take(self);
        self.physical = held;
        self.ignore_up = 0xff;
        // A repeating key must not trigger a second paste or shortcut.
        // A new physical press will re-assert any necessary modifiers.
        for (key, previous) in self.binding.iter_mut().zip(old.binding) {
            if previous.key != 0 {
                key.key = -1;
            }
        }
        release
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const WIN: Options = Options {
        source: WINDOWS,
        target: MAC,
        map: true,
        modern: true,
        move_files: false,
    };
    const APPLE: Options = Options {
        source: MAC,
        target: WINDOWS,
        ..WIN
    };
    fn send(k: &mut Keyboard, o: Options, events: &[i32]) -> Vec<Input> {
        let mut out = Vec::new();
        for &n in events {
            k.process(key(n.abs(), n > 0), o, |m| out.push(m), || false);
        }
        out
    }
    fn tap_target(k: &mut Keyboard, usage: i32, mask: u8) -> Vec<Input> {
        let mut events = Vec::new();
        let tap = TargetTap::new(usage, mask.into()).unwrap();
        k.target_tap(tap, |event| events.push(event));
        events
    }
    #[test]
    fn finder_move_here_uses_only_control_v_for_an_active_file_cut() {
        let o = Options {
            move_files: true,
            ..APPLE
        };
        for cmd in [227, 231] {
            for alt in [226, 230] {
                let (mask, keycode) = chord(o, &[alt, cmd, V]);
                assert_eq!((folded(mask), keycode), (CTRL, V));
                assert_ne!(chord(APPLE, &[alt, cmd, V]), (CTRL, V));
                let mut k = Keyboard::default();
                send(&mut k, o, &[cmd, alt]);
                let mut sent = vec![];
                assert!(k.paste(o, |i| sent.push(i)));
                assert_eq!(sent.iter().filter(|i| i.x == V && i.y == 1).count(), 1);
                assert!(!k.paste(APPLE, |_| panic!()));
            }
        }
    }
    #[test]
    fn target_taps_restore_every_held_modifier_and_side() {
        for held in 0..=u8::MAX {
            let mut k = Keyboard::default();
            let o = Options { map: false, ..WIN };
            for bit in 0..8 {
                if held & (1 << bit) != 0 {
                    send(&mut k, o, &[224 + bit]);
                }
            }
            for mask in 0..16 {
                let mut state = held;
                let mut taps = vec![];
                for event in tap_target(&mut k, 6, mask) {
                    assert!(event.valid() && event.kind == KEY);
                    if event.x < 224 {
                        assert_eq!(folded(state), mask);
                        taps.push(event);
                    } else {
                        let bit = 1 << (event.x - 224);
                        assert_ne!(state & bit != 0, event.y != 0);
                        // A matching held modifier must keep its original side.
                        assert_eq!(folded(held) & mask & folded(bit), 0);
                        state ^= bit;
                    }
                }
                assert_eq!(taps, [key(6, true), key(6, false)]);
                assert_eq!((state, k.physical, k.sent), (held, held, held));
            }
        }
    }
    #[test]
    fn target_taps_do_not_release_physical_or_remapped_keys() {
        let mut k = Keyboard::default();
        // Mac Cmd+Left holds Home on Windows. Neither an on-screen Home
        // nor an on-screen Left may disturb that binding.
        send(&mut k, APPLE, &[227, LEFT]);
        assert!(tap_target(&mut k, HOME, CTRL).is_empty());
        assert!(tap_target(&mut k, LEFT, 0).is_empty());
        let released = send(&mut k, APPLE, &[-LEFT, -227]);
        assert_eq!(released.iter().filter(|e| e.x == HOME).count(), 1);
        assert!(released.contains(&key(HOME, false)));
        assert!(send(&mut k, APPLE, &[226]).is_empty());
        assert_eq!(tap_target(&mut k, 4, 0), [key(4, true), key(4, false)]);
        // An originally deferred Option must not open the Start menu.
        assert!(send(&mut k, APPLE, &[-226]).is_empty());
    }
    fn chord(o: Options, keys: &[i32]) -> (u8, i32) {
        let mut k = Keyboard::default();
        let events = keys
            .iter()
            .copied()
            .chain(keys.iter().rev().map(|v| -v))
            .collect::<Vec<_>>();
        let mut mods = 0u8;
        let mut seen = vec![];
        let mut keys_held = [false; 224];
        for ev in send(&mut k, o, &events) {
            assert!(ev.valid());
            if ev.kind == IME {
                seen.push((mods, -1));
                continue;
            }
            if ev.x >= 224 {
                let bit = 1 << (ev.x - 224);
                assert_ne!(mods & bit != 0, ev.y != 0);
                mods ^= bit;
            } else {
                if ev.y != 0 {
                    seen.push((mods, ev.x));
                }
                keys_held[ev.x as usize] = ev.y != 0;
            }
        }
        assert_eq!(mods, 0);
        assert!(!keys_held.contains(&true));
        assert_eq!(seen.len(), 1, "unexpected events for {keys:?}: {seen:?}");
        seen[0]
    }
    #[test]
    fn word_line_document_and_shift_selection_are_bidirectional() {
        for (a, b) in [(LEFT, HOME), (RIGHT, END_KEY)] {
            assert_eq!(chord(WIN, &[b]), (GUI, a));
            assert_eq!(chord(APPLE, &[227, a]), (0, b));
            assert_eq!(chord(WIN, &[225, b]), (GUI | SHIFT, a));
            assert_eq!(chord(APPLE, &[227, 225, a]), (SHIFT, b));
        }
        for (a, b) in [(UP, HOME), (DOWN, END_KEY)] {
            assert_eq!(chord(WIN, &[224, b]), (GUI, a));
            assert_eq!(chord(APPLE, &[227, a]), (CTRL, b));
            assert_eq!(chord(WIN, &[224, 225, b]), (GUI | SHIFT, a));
            assert_eq!(chord(APPLE, &[227, 225, a]), (CTRL | SHIFT, b));
        }
        for k in [LEFT, RIGHT, UP, DOWN, 42, 76] {
            assert_eq!(chord(WIN, &[224, k]), (ALT, k));
            assert_eq!(chord(APPLE, &[226, k]), (CTRL, k));
            assert_eq!(chord(WIN, &[224, 225, k]), (ALT | SHIFT, k));
            assert_eq!(chord(APPLE, &[226, 225, k]), (CTRL | SHIFT, k));
        }
    }
    #[test]
    fn shortcuts_clipboard_redo_switching_and_history() {
        for k in [4, 6, 9, 15, 17, 18, 19, 21, 22, 23, 25, 26, 27, 29, 45, 46] {
            assert_eq!(chord(WIN, &[224, k]), (GUI, k));
            assert_eq!(chord(APPLE, &[227, k]), (CTRL, k));
        }
        for (win, usage, mac, keycode) in [
            (226, TAB, 227, TAB),
            (226, 61, 227, 20),
            (226, LEFT, 227, 47),
            (226, RIGHT, 227, 48),
            (224, TAB, 224, TAB),
        ] {
            assert_eq!(chord(WIN, &[win, usage]), (1 << (mac - 224), keycode));
            assert_eq!(chord(APPLE, &[mac, keycode]), (1 << (win - 224), usage));
        }
        assert_eq!(chord(WIN, &[224, 28]), (GUI | SHIFT, 29));
        assert_eq!(chord(APPLE, &[227, 225, 29]), (CTRL, 28));
        assert_eq!(chord(APPLE, &[227, 226, LEFT]), (CTRL | SHIFT, TAB));
        assert_eq!(chord(WIN, &[224, 225, TAB]), (CTRL | SHIFT, TAB));
        assert_eq!(chord(WIN, &[224, 73]), (GUI, 6));
        assert_eq!(chord(WIN, &[225, 73]), (GUI, V));
        assert_eq!(chord(WIN, &[70]), (GUI | SHIFT, 32));
        assert_eq!(chord(APPLE, &[227, 225, 32]), (0, 70));
    }
    #[test]
    fn windows_ctrl_space_is_macos_command_space_even_on_legacy_links() {
        for modern in [true, false] {
            let o = Options { modern, ..WIN };
            for (ctrl, cmd) in [(224, 227), (228, 231)] {
                let mut kb = Keyboard::default();
                let actual = send(&mut kb, o, &[ctrl, SPACE, -SPACE, -ctrl]);
                assert_eq!(
                    actual,
                    [
                        key(cmd, true),
                        key(SPACE, true),
                        key(SPACE, false),
                        key(cmd, false)
                    ]
                );
                assert_eq!((kb.physical, kb.sent), (0, 0));
                assert_eq!(
                    chord(Options { map: false, ..o }, &[ctrl, SPACE]),
                    (1 << (ctrl - 224), SPACE)
                );
            }
            assert_eq!(chord(o, &[224, 225, SPACE]), (GUI | SHIFT, SPACE));
            assert_eq!(
                chord(Options { modern, ..APPLE }, &[227, SPACE]),
                (CTRL, SPACE)
            );
        }
    }
    #[test]
    fn ime_modern_and_legacy_chords_are_emitted_once() {
        for (o, modifier) in [(WIN, 227), (APPLE, 224)] {
            assert_eq!(chord(o, &[modifier, SPACE]), (0, -1));
            assert_eq!(
                chord(Options { modern: false, ..o }, &[modifier, SPACE]),
                (if o.target == MAC { CTRL } else { GUI }, SPACE)
            );
            let mut k = Keyboard::default();
            let events = send(&mut k, o, &[modifier, SPACE, SPACE, -SPACE, -modifier]);
            assert_eq!(events.iter().filter(|m| m.kind == IME).count(), 1);
        }
        for o in [WIN, APPLE] {
            let mut k = Keyboard::default();
            let mut out = vec![];
            k.process(
                Input {
                    kind: SWITCH_APP,
                    x: 0,
                    y: 0,
                },
                o,
                |m| out.push(m),
                || false,
            );
            let modifier = if o.target == MAC { 227 } else { 226 };
            assert_eq!(
                out,
                [
                    key(modifier, true),
                    key(TAB, true),
                    key(TAB, false),
                    key(modifier, false)
                ]
            );
        }
    }
    #[test]
    fn no_spurious_logo_press_repeats_and_reversed_release() {
        let mut k = Keyboard::default();
        let events = send(&mut k, APPLE, &[226, LEFT, LEFT, -226, -LEFT]);
        assert_eq!(
            events,
            [
                key(224, true),
                key(LEFT, true),
                key(LEFT, true),
                key(224, false),
                key(LEFT, false)
            ]
        );
        assert_eq!(
            send(&mut k, APPLE, &[226, -226]),
            [key(227, true), key(227, false)]
        );
        assert_eq!(chord(WIN, &[228, 6]), (GUI << 4, 6));
        assert_eq!(chord(APPLE, &[231, 6]), (CTRL << 4, 6));
        assert_eq!(chord(WIN, &[228, 229, LEFT]), ((ALT | SHIFT) << 4, LEFT));
        assert_eq!(chord(APPLE, &[230, 229, LEFT]), ((CTRL | SHIFT) << 4, LEFT));
        let events = send(&mut k, APPLE, &[227, LEFT, -227, -LEFT]);
        assert!(events.contains(&key(HOME, false)));
        assert!(!events.contains(&key(LEFT, false)));
    }
    #[test]
    fn reset_game_and_same_os_keep_physical_keys() {
        let mut k = Keyboard::default();
        for o in [
            Options { map: false, ..WIN },
            Options {
                target: WINDOWS,
                ..WIN
            },
        ] {
            assert_eq!(chord(o, &[224, SPACE]), (CTRL, SPACE));
            assert_eq!(chord(o, &[224, LEFT]), (CTRL, LEFT));
        }
        assert_eq!(send(&mut k, WIN, &[224]), [key(227, true)]);
        let mut events = vec![];
        for i in [
            Input {
                kind: RESET,
                x: 0,
                y: 0,
            },
            key(224, false),
            Input {
                kind: RAW_KEY,
                x: 224,
                y: 1,
            },
            Input {
                kind: RAW_KEY,
                x: LEFT,
                y: 1,
            },
            Input {
                kind: RAW_KEY,
                x: 224,
                y: 0,
            },
            Input {
                kind: RAW_KEY,
                x: LEFT,
                y: 0,
            },
        ] {
            k.process(i, WIN, |m| events.push(m), || panic!());
        }
        assert_eq!(
            events,
            [
                Input {
                    kind: RESET,
                    x: 0,
                    y: 0
                },
                key(224, true),
                key(LEFT, true),
                key(224, false),
                key(LEFT, false)
            ]
        );
    }
    #[test]
    fn physical_mode_does_not_change_modifiers_on_wheel_or_trigger_files() {
        for o in [WIN, APPLE] {
            let mut k = Keyboard::default();
            let mut out = vec![];
            let raw = |x, y| Input {
                kind: RAW_KEY,
                x,
                y,
            };
            let wheel = Input {
                kind: RAW_WHEEL,
                x: 0,
                y: 120,
            };
            for i in [raw(224, 1), raw(V, 1), raw(V, 0), wheel, raw(224, 0)] {
                assert!(valid_viewer_input(i));
                k.process(
                    i,
                    o,
                    |e| out.push(e),
                    || panic!("game key intercepted as a file transfer"),
                );
            }
            assert_eq!(
                out,
                [
                    key(224, true),
                    key(V, true),
                    key(V, false),
                    Input { kind: 4, ..wheel },
                    key(224, false)
                ]
            );
        }
    }
    #[test]
    fn file_paste_consumes_repeat_and_blocks_unrelated_modifier() {
        for (o, primary, target) in [(WIN, 224, 227), (APPLE, 227, 224)] {
            let mut k = Keyboard::default();
            let mut events = vec![];
            let mut count = 0;
            for n in [primary, V, V, -V, -primary] {
                k.process(
                    key(n.abs(), n > 0),
                    o,
                    |e| events.push(e),
                    || {
                        count += 1;
                        true
                    },
                );
            }
            assert_eq!(count, 1);
            assert_eq!(events, [key(target, true), key(target, false)]);
            events.clear();
            assert!(k.paste(o, |e| events.push(e)));
            assert_eq!(
                events,
                [
                    key(target, true),
                    key(V, true),
                    key(V, false),
                    key(target, false)
                ]
            );
            send(&mut k, o, &[225]);
            assert!(!k.paste(o, |_| panic!()));
        }
    }
    #[test]
    fn focus_and_link_loss_do_not_leave_a_held_chord_or_repeat_a_consumed_action() {
        let mut k = Keyboard::default();
        assert_eq!(send(&mut k, WIN, &[224, 6]), [key(227, true), key(6, true)]);
        assert!(k.disconnected());
        assert!(send(&mut k, WIN, &[6, -6]).is_empty());
        assert_eq!(
            send(&mut k, WIN, &[25, -25, -224]),
            [
                key(227, true),
                key(25, true),
                key(25, false),
                key(227, false)
            ]
        );
        assert!(!k.disconnected());
        assert_eq!(
            send(&mut k, APPLE, &[226, -226]),
            [key(227, true), key(227, false)]
        );
        assert!(send(&mut k, APPLE, &[226]).is_empty());
        k.disconnected();
        assert!(send(&mut k, APPLE, &[-226]).is_empty());
        assert_eq!(send(&mut k, WIN, &[224, 6]), [key(227, true), key(6, true)]);
        k.reset();
        assert!(send(&mut k, WIN, &[-6, -224]).is_empty());
        assert_eq!(
            send(&mut k, WIN, &[25, -25]),
            [key(25, true), key(25, false)]
        );
    }
    #[test]
    fn control_click_and_side_buttons_are_mapped_except_in_game_mode() {
        let mut k = Keyboard::default();
        let button = |x, y| Input { kind: BUTTON, x, y };
        let raw = |x, y| Input {
            kind: RAW_BUTTON,
            x,
            y,
        };
        let mut out = vec![];
        for input in [key(224, true), button(1, 1), key(224, false), button(1, 0)] {
            k.process(input, APPLE, |i| out.push(i), || false);
        }
        assert_eq!(out, [button(2, 1), button(2, 0)]);
        for (n, keycode) in [(4, 47), (5, 48)] {
            out.clear();
            for input in [button(n, 1), button(n, 0), raw(n, 1), raw(n, 0)] {
                k.process(input, WIN, |i| out.push(i), || false);
            }
            assert_eq!(
                out,
                [
                    key(227, true),
                    key(keycode, true),
                    key(keycode, false),
                    key(227, false),
                    button(n, 1),
                    button(n, 0)
                ]
            );
        }
    }
    #[test]
    fn left_and_right_modifiers_survive_arbitrary_key_release_order() {
        for o in [WIN, APPLE] {
            // Include every modifier combination and both key/modifier
            // release orders. A chord may not leave any remote key down.
            for mask in 0..=255u8 {
                for usage in [
                    4, 6, 20, 25, 28, 29, 42, 43, 44, 47, 48, 61, 70, 73, 74, 76, 77, 79, 80, 81,
                    82,
                ] {
                    for reverse in [true, false] {
                        let mut k = Keyboard::default();
                        let pressed = (0..8)
                            .filter(|bit| mask & (1 << bit) != 0)
                            .map(|bit| 224 + bit);
                        let down = pressed.clone().chain([usage]);
                        let up = if reverse {
                            down.clone().rev().map(|i| -i).collect::<Vec<_>>()
                        } else {
                            down.clone().map(|i| -i).collect()
                        };
                        let events = down.chain(up).collect::<Vec<_>>();
                        let mut held = [false; 232];
                        for e in send(&mut k, o, &events) {
                            assert!(e.valid());
                            if e.kind == KEY {
                                held[e.x as usize] = e.y != 0;
                            }
                        }
                        assert!(!held.contains(&true), "mask={mask} usage={usage}");
                    }
                }
            }
        }
    }
}
