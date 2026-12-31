use crate::protocol::{Input, MOVE, RESET};
use anyhow::{ensure, Result};
use bytes::Bytes;
use std::{
    collections::VecDeque,
    sync::Mutex,
    time::{Duration, Instant},
};
use tokio::sync::Notify;
#[derive(Default)]
struct History {
    base: u32,
    sent: usize,
    // Sent before the most recent display change. Sequence numbers remain
    // valid until acknowledged, but those gestures must never be replayed.
    retired: usize,
    // Only the remote state of the eight modifier keys is retained.
    // The host releases them on loss even if it already confirmed key-down.
    modifiers: u8,
    paused_at: Option<usize>,
    items: VecDeque<(Instant, Input)>,
}
#[derive(Default)]
pub(crate) struct Queue {
    history: Mutex<History>,
    ready: Notify,
}
impl History {
    fn ack(&mut self, n: u32) -> Result<()> {
        let count = n.wrapping_sub(self.base) as usize;
        ensure!(count <= self.sent, "输入回执超出已发送范围");
        if let Some(mark) = &mut self.paused_at {
            *mark = mark.saturating_sub(count);
        }
        let ignored = count.min(self.retired);
        self.retired -= ignored;
        for (_, event) in self.items.drain(..count).skip(ignored) {
            if event.kind == RESET {
                self.modifiers = 0;
            } else if event.kind == 5 && (224..=231).contains(&event.x) {
                let bit = 1 << (event.x - 224);
                if event.y != 0 {
                    self.modifiers |= bit;
                } else {
                    self.modifiers &= !bit;
                }
            }
        }
        self.sent -= count;
        self.base = n;
        Ok(())
    }
}
impl Queue {
    // A display change is a focus boundary. Preserve sequence numbers for
    // packets already sent, but never replay a gesture on a different screen.
    pub(crate) fn discard_unsent(&self) {
        let mut h = self.history.lock().unwrap();
        let sent = h.sent;
        h.items.truncate(sent);
        h.retired = sent;
        h.paused_at = h.paused_at.map(|n| n.min(sent));
        h.modifiers = 0;
    }
    pub fn pause(&self, release: bool) {
        let mut h = self.history.lock().unwrap();
        if release {
            h.items.push_back((
                Instant::now(),
                Input {
                    kind: RESET,
                    x: 0,
                    y: 0,
                },
            ));
        }
        h.paused_at = Some(h.items.len());
    }
    pub fn ack(&self, n: u32) -> Result<()> {
        self.history.lock().unwrap().ack(n)?;
        self.ready.notify_one();
        Ok(())
    }
    #[cfg(test)]
    fn resume(&self, n: u32) -> Result<(usize, usize)> {
        self.resume_with(n, || {})
    }
    pub fn resume_with(&self, n: u32, discard_tail: impl FnOnce()) -> Result<(usize, usize)> {
        let mut h = self.history.lock().unwrap();
        h.ack(n)?;
        h.sent = 0;
        let retired = std::mem::take(&mut h.retired);
        h.items.drain(..retired);
        h.paused_at = h.paused_at.map(|n| n.saturating_sub(retired));
        let count = h.items.len();
        let mark = h.paused_at.take().unwrap_or(count).min(count);
        let mut held = std::mem::take(&mut h.modifiers);
        let mut skipped = 0;
        // An expired batch may start with only half of a shortcut. Never replay
        // part of it. The host releases held buttons and modifiers on link loss.
        if h.items
            .front()
            .is_some_and(|(time, _)| time.elapsed() > Duration::from_secs(2))
        {
            // Never cut through a chord. The explicit outage boundary is
            // safe because the viewer re-asserts modifiers for new actions.
            let keep_new = h
                .items
                .get(mark)
                .is_some_and(|(stamp, _)| stamp.elapsed() <= Duration::from_secs(2));
            let drop_count = if keep_new { mark } else { count };
            let pos = h
                .items
                .drain(..drop_count)
                .rev()
                .find(|(_, e)| e.kind == MOVE);
            if !keep_new {
                discard_tail();
            }
            if let Some(position) =
                pos.filter(|_| h.items.front().is_none_or(|(_, e)| e.kind != MOVE))
            {
                h.items.push_front(position);
            }
            skipped = count - h.items.len();
        } else if held != 0 {
            // Re-establish only modifiers needed by an unconfirmed action.
            // Replaying a bare Win press/release could open the Start menu.
            let mut needed = 0u8;
            for (_, e) in h.items.iter().take(mark) {
                match e.kind {
                    RESET => break,
                    5 if (224..=231).contains(&e.x) => held &= !(1 << (e.x - 224)),
                    5 | 3 if e.y != 0 => needed |= held,
                    4 => needed |= held,
                    _ => {}
                }
            }
            if let Some(&(stamp, _)) = h.items.front() {
                for bit in (0..8).rev() {
                    if needed & (1 << bit) != 0 {
                        h.items.push_front((
                            stamp,
                            Input {
                                kind: 5,
                                x: 224 + bit,
                                y: 1,
                            },
                        ));
                    }
                }
            }
        }
        self.ready.notify_one();
        Ok((count - skipped, skipped + retired))
    }
    pub fn push(&self, input: Input) {
        let mut h = self.history.lock().unwrap();
        let now = Instant::now();
        let count = h.items.len();
        if count > h.paused_at.unwrap_or(h.sent)
            && count - h.sent >= 4
            && matches!(input.kind, 1 | 2 | 4)
        {
            if let Some((stamp, previous)) =
                h.items.back_mut().filter(|(_, e)| e.kind == input.kind)
            {
                let combined = if input.kind == MOVE {
                    input
                } else {
                    Input {
                        kind: input.kind,
                        x: input.x + previous.x,
                        y: input.y + previous.y,
                    }
                };
                if combined.valid() {
                    *previous = combined;
                    *stamp = now;
                    return;
                }
            }
        }
        if count >= 4096 {
            // Bound memory even if a local input device floods the dormant session.
            // Preserve the immutable sent prefix; discard the remaining gesture as a unit.
            let sent = h.sent;
            h.items.truncate(sent);
            h.paused_at = h.paused_at.map(|mark| mark.min(sent));
            h.items.push_back((
                now,
                Input {
                    kind: RESET,
                    x: 0,
                    y: 0,
                },
            ));
        } else {
            h.items.push_back((now, input))
        }
        self.ready.notify_one();
    }
    pub async fn next(&self, keep: bool) -> Bytes {
        loop {
            {
                let mut h = self.history.lock().unwrap();
                if h.sent < 2048 {
                    if let Some((_, input)) = h.items.get(h.sent).copied() {
                        let seq = h.base.wrapping_add(h.sent as u32).wrapping_add(1);
                        let packet = input.encode(seq);
                        if keep {
                            h.sent += 1
                        } else {
                            h.base = seq;
                            h.items.pop_front();
                        }
                        return packet;
                    }
                }
            }
            self.ready.notified().await;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn key(x: i32, y: i32) -> Input {
        Input { kind: 5, x, y }
    }
    #[tokio::test]
    async fn display_switch_retires_unconfirmed_moves_and_modifiers_before_rejoin() {
        for accepted in 0..=2 {
            let q = Queue::default();
            for i in [
                key(227, 1),
                Input {
                    kind: 3,
                    x: 1,
                    y: 1,
                },
            ] {
                q.push(i);
                q.next(true).await;
            }
            q.push(key(25, 1));
            q.discard_unsent();
            q.push(key(8, 1));
            q.next(true).await;
            q.pause(false);
            assert_eq!(q.resume(accepted).unwrap(), (1, 2 - accepted as usize));
            let history = q.history.lock().unwrap();
            assert_eq!(history.items.len(), 1);
            assert_eq!(history.items[0].1, key(8, 1));
        }
    }
    #[tokio::test]
    async fn reconnect_never_replays_half_a_shortcut_as_unmodified_text() {
        let q = Queue::default();
        for input in [key(227, 1), key(6, 1), key(6, 0), key(227, 0)] {
            q.push(input);
            q.next(true).await;
        }
        q.pause(false);
        // The host acknowledged Command, then released it during the outage.
        assert_eq!(q.resume(1).unwrap(), (3, 0));
        let replay: Vec<_> = q
            .history
            .lock()
            .unwrap()
            .items
            .iter()
            .map(|(_, e)| *e)
            .collect();
        assert_eq!(replay, [key(227, 1), key(6, 1), key(6, 0), key(227, 0)]);
        for _ in &replay {
            q.next(true).await;
        }
        q.ack(5).unwrap();
        assert!(q.history.lock().unwrap().items.is_empty());
    }
    #[tokio::test]
    async fn reconnect_does_not_open_start_when_only_the_keyup_is_missing() {
        let q = Queue::default();
        for input in [key(227, 1), key(8, 1), key(8, 0), key(227, 0)] {
            q.push(input);
            q.next(true).await;
        }
        q.pause(false);
        assert_eq!(q.resume(3).unwrap(), (1, 0));
        let h = q.history.lock().unwrap();
        assert_eq!(h.items[0].1, key(227, 0));
        assert_eq!(h.items.len(), 1);
    }
    #[test]
    fn a_fresh_complete_gesture_after_the_pause_survives_an_expired_batch() {
        let q = Queue::default();
        let now = Instant::now();
        q.history
            .lock()
            .unwrap()
            .items
            .push_back((now - Duration::from_secs(8), key(227, 1)));
        q.pause(true);
        q.push(key(6, 1));
        q.push(key(6, 0));
        let result = q.resume(0).unwrap();
        assert_eq!(result.0, 2);
        let h = q.history.lock().unwrap();
        assert_eq!(h.items[0].1, key(6, 1));
        assert_eq!(h.items[1].1, key(6, 0));
    }
    #[test]
    fn clearing_a_stale_batch_never_delivers_a_late_paste_or_click() {
        let q = Queue::default();
        let stamp = Instant::now();
        q.history.lock().unwrap().items.push_back((
            stamp - Duration::from_secs(8),
            Input {
                kind: 5,
                x: 25,
                y: 1,
            },
        ));
        q.history.lock().unwrap().items.push_back((
            stamp,
            Input {
                kind: 3,
                x: 1,
                y: 1,
            },
        ));
        q.history.lock().unwrap().items.push_back((
            stamp,
            Input {
                kind: MOVE,
                x: 40,
                y: 18,
            },
        ));
        assert_eq!(q.resume(0).unwrap(), (1, 2));
        let g = q.history.lock().unwrap();
        assert_eq!(g.items.len(), 1);
        assert_eq!(
            g.items[0].1,
            Input {
                kind: MOVE,
                x: 40,
                y: 18
            }
        );
    }
    #[tokio::test]
    async fn confirmed_input_cannot_be_transmitted_twice() {
        let q = Queue::default();
        q.push(Input {
            kind: 3,
            x: 1,
            y: 1,
        });
        q.push(Input {
            kind: 3,
            x: 1,
            y: 0,
        });
        let a = q.next(true).await;
        let b = q.next(true).await;
        assert_ne!(a, b);
        assert!(q.ack(3).is_err());
        assert_eq!(q.resume(1).unwrap(), (1, 0));
        assert_eq!(q.next(true).await, b);
        assert!(q.ack(2).is_ok());
        assert!(q.history.lock().unwrap().items.is_empty());
    }
    #[test]
    fn burst_of_mouse_motion_does_not_drop_a_button_release() {
        let q = Queue::default();
        for _ in 0..9000 {
            q.push(Input {
                kind: 2,
                x: 1,
                y: -2,
            });
        }
        q.push(Input {
            kind: 3,
            x: 1,
            y: 0,
        });
        let h = q.history.lock().unwrap();
        assert!(h.items.len() < 100);
        assert_eq!(
            h.items
                .iter()
                .filter(|(_, e)| e.kind == 2)
                .map(|(_, e)| e.x)
                .sum::<i32>(),
            9000
        );
        assert_eq!(
            h.items.back().unwrap().1,
            Input {
                kind: 3,
                x: 1,
                y: 0
            }
        );
    }
}
