//! Deliver complete pictures to the native playback loop. An ordered RGB
//! update has already been decoded against its predecessor on the reader
//! thread. If several arrive together, present only the freshest of them.
//! Compressed access units, display changes and raw API reads stay ordered.
use super::*;

pub(crate) const VIDEO_SLOTS: usize = 3;

pub(crate) struct Inbox {
    rx: sync::Receiver<Media>,
    ahead: Option<Media>,
}

impl Inbox {
    pub(super) fn new(rx: sync::Receiver<Media>) -> Self {
        Self { rx, ahead: None }
    }

    pub(crate) fn try_recv(&mut self) -> Result<Media, sync::TryRecvError> {
        self.ahead.take().map_or_else(|| self.rx.try_recv(), Ok)
    }

    #[cfg(test)]
    pub(crate) fn try_iter(&mut self) -> impl Iterator<Item = Media> + '_ {
        std::iter::from_fn(|| self.try_recv().ok())
    }

    fn picture(&mut self, wait: Duration) -> Option<Media> {
        self.ahead
            .take()
            .or_else(|| self.rx.recv_timeout(wait).ok())
    }

    // A single nonmatching item stays at the head for the next call. Never
    // wait to build a batch. Bound the work even if the sender keeps up.
    fn newest(&mut self, current: &mut Media) -> usize {
        let Some(dimensions) = complete_rgb(current) else {
            return 0;
        };
        let mut skipped = 0;
        for _ in 1..VIDEO_SLOTS {
            let Ok(next) = self.try_recv() else { break };
            if complete_rgb(&next) != Some(dimensions) {
                self.ahead = Some(next);
                break;
            }
            *current = next;
            skipped += 1;
        }
        skipped
    }
}

fn complete_rgb(media: &Media) -> Option<(u32, u32)> {
    let Media::Video(frame) = media else {
        return None;
    };
    let (w, h) = (frame.width, frame.height);
    (frame.codec == crate::desktop::RGB
        && !frame.key
        && w.max(h) >= 2560
        && Some(frame.data.len()) == crate::still::raw_len(w, h))
    .then_some((w, h))
}

impl Session {
    pub(crate) fn receive_media(&self, wait: Duration, smooth: Option<bool>) -> Option<Media> {
        let desktop = &self.still.rgb;
        let render = smooth.filter(|_| !self.host && self.feature(SHARP));
        let delay = render.map_or(wait, |on| desktop.wait(wait, on));
        let mut queue = self.media.lock().unwrap();
        let mut media = if self.host && self.deferred_display_reset() {
            Media::Input(Input {
                kind: RESET,
                x: 0,
                y: 0,
            })
        } else if let Some(media) = queue.picture(delay) {
            media
        } else {
            // A real picture arriving during prediction takes priority.
            let local = desktop.prediction(render?)?;
            queue.try_recv().unwrap_or(Media::Video(local))
        };
        let skipped = if render.is_some() {
            queue.newest(&mut media)
        } else {
            0
        };
        drop(queue);
        // Release only the replaced pictures. The final lease stays with
        // the native renderer until ld_release, including on a reconnect.
        for _ in 0..skipped {
            self.video_consumed();
        }
        self.space.notify_one();
        Some(media)
    }
}
