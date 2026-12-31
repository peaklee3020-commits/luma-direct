//! Reachability checks for one authenticated session. A request does not
//! establish reachability. Only a fresh reply returning our nonce on the
//! very socket and address pair that sent it can add an RTT sample.
use super::quality::{self, Quality, WINDOW};
use ring::{
    hmac,
    rand::{SecureRandom, SystemRandom},
};
use std::{
    collections::VecDeque,
    time::{Duration, Instant},
};

// First byte cannot be a QUIC packet with the fixed bit set. The connection
// also has its own application key, independent of the resumption secret.
const MAGIC: &[u8; 8] = b"\0LDpath8";
const SMALL: usize = 64;
pub(super) const LARGE: usize = 1200;
const DEAD: Duration = Duration::from_millis(850);
const SIZE_LIFETIME: Duration = Duration::from_secs(24);
const SIZE_REFRESH: Duration = Duration::from_secs(16);
const SIZE_RETRY: Duration = Duration::from_secs(1);
const READY: u8 = 1;
const CHOSEN: u8 = 2;
const REPLY: u8 = 4;
const HOST: u8 = 8;

#[derive(Clone, Copy)]
pub(super) struct Pair {
    pub local: u8,
    pub remote: u8,
}
impl Pair {
    pub fn reverse(self) -> Self {
        Self {
            local: self.remote,
            remote: self.local,
        }
    }
}

struct Sent {
    nonce: [u8; 16],
    at: Instant,
    len: usize,
    response: Option<u32>,
}

#[derive(Default)]
pub(super) struct History {
    pending: VecDeque<Sent>,
    last: Option<Instant>,
    last_sent: Option<Instant>,
    answered: Option<Instant>,
    sized: Option<Instant>,
    size_attempt: Option<Instant>,
    peer_ready: bool,
    pub(super) chosen: bool,
}

pub(super) struct Proof {
    key: hmac::Key,
    host: bool,
}
impl Proof {
    pub fn new(key: &[u8], host: bool) -> Self {
        Self {
            key: hmac::Key::new(hmac::HMAC_SHA256, key),
            host,
        }
    }
    fn sign(&self, packet: &mut [u8], pair: Pair, flags: u8) {
        packet[..8].copy_from_slice(MAGIC);
        packet[8] = flags | if self.host { HOST } else { 0 };
        packet[9] = pair.local;
        packet[10] = pair.remote;
        let (head, tag) = packet.split_at_mut(packet.len() - 32);
        tag.copy_from_slice(hmac::sign(&self.key, head).as_ref());
    }
    pub fn reserved(p: &[u8]) -> bool {
        matches!(p.len(), SMALL | LARGE) && p.starts_with(MAGIC)
    }
    fn check(&self, p: &[u8], from: Pair) -> bool {
        if !Self::reserved(p)
            || p[8] & !15 != 0
            || (p[8] & HOST != 0) == self.host
            || p[9] != from.local
            || p[10] != from.remote
        {
            return false;
        }
        let (head, tag) = p.split_at(p.len() - 32);
        hmac::verify(&self.key, head, tag).is_ok()
    }
}

impl History {
    pub fn recent(&self, now: Instant) -> bool {
        self.last.is_some_and(|t| now.duration_since(t) <= DEAD)
    }
    pub fn retry_due(&self, now: Instant, on_fallback: bool) -> bool {
        // An inbound request may be the first hint that the other peer's
        // NAT mapping opened. Qualify the reverse direction immediately.
        if self.answered.is_some_and(|t| now.duration_since(t) <= DEAD) {
            return true;
        }
        // Spread the old six-per-twelve-second budget across the interval.
        // As long as we need a relay or TCP, revisit cold UDP paths sooner.
        let interval = Duration::from_millis(if on_fallback { 500 } else { 2000 });
        self.pending
            .back()
            .is_none_or(|p| now.duration_since(p.at) >= interval)
    }
    // Adapt warning and switchover thresholds to this path's RTT. An RTT
    // spike can prepare a spare transport, but cannot move media by itself.
    pub fn quiet(&self, now: Instant, q: Quality, minimum: u64) -> bool {
        let age = Duration::from_millis(minimum) + Duration::from_micros(u64::from(q.rtt) * 2);
        self.last.is_none_or(|t| now.duration_since(t) > age)
    }
    pub fn stalled(&self, now: Instant, q: Quality, fast: bool) -> bool {
        // With two missed probes, a short Wi-Fi hiccup that straddled two
        // timer callbacks would look like an outage. Require three actual
        // unanswered requests, not merely elapsed time on a busy runtime.
        self.quiet(now, q, if fast { 145 } else { 235 })
            && self
                .pending
                .iter()
                .rev()
                .take_while(|s| s.response.is_none())
                .take(3)
                .count()
                >= 3
    }
    fn expire(&mut self, now: Instant) {
        if self.last.is_some() && !self.recent(now) {
            // A returning NIC must prove its new RTT and MTU, even if
            // the OS assigned the old address again.
            self.requalify();
        }
    }
    pub fn requalify(&mut self) {
        *self = Self {
            answered: self.answered,
            ..Self::default()
        };
    }
    // The interval between ticks changes as routes come and go. Renew from
    // the last successful full-size reply, independently of the tick rate.
    // A single lost renewal must not revoke an otherwise healthy route.
    fn renew_size(&self, now: Instant) -> bool {
        self.sized
            .is_none_or(|t| now.duration_since(t) >= SIZE_REFRESH)
            && self
                .size_attempt
                .is_none_or(|t| now.duration_since(t) >= SIZE_RETRY)
    }
    fn local(&self, now: Instant) -> Option<Quality> {
        if !self.recent(now)
            || self
                .sized
                .is_none_or(|t| now.duration_since(t) > SIZE_LIFETIME)
        {
            return None;
        }
        let mut values = [0; WINDOW];
        let (mut count, mut missed) = (0, 0);
        for s in &self.pending {
            if let Some(us) = s.response {
                values[count] = us;
                count += 1;
            } else if now.duration_since(s.at) > Duration::from_millis(430) {
                missed += 1;
            }
        }
        quality::measured(&values[..count], missed, self.last_sent?)
    }
    pub fn quality(&self, now: Instant) -> Option<Quality> {
        self.peer_ready.then(|| self.local(now)).flatten()
    }
    pub fn request<'a>(
        &mut self,
        key: &Proof,
        pair: Pair,
        now: Instant,
        warmup: bool,
        out: &'a mut [u8; LARGE],
    ) -> Option<&'a [u8]> {
        self.expire(now);
        let mut nonce = [0; 16];
        SystemRandom::new().fill(&mut nonce).ok()?;
        let len = if self.recent(now) && (warmup || self.renew_size(now)) {
            self.size_attempt = Some(now);
            LARGE
        } else {
            SMALL
        };
        let p = &mut out[..len];
        p.fill(0);
        p[16..32].copy_from_slice(&nonce);
        key.sign(p, pair, 0);
        if self.pending.len() == WINDOW {
            self.pending.pop_front();
        }
        self.pending.push_back(Sent {
            nonce,
            at: now,
            len,
            response: None,
        });
        Some(p)
    }
    // Returns a response only for a valid request, never for a reply.
    pub fn incoming<'a>(
        &mut self,
        key: &Proof,
        pair: Pair,
        p: &[u8],
        now: Instant,
        selected: bool,
        out: &'a mut [u8; LARGE],
    ) -> Option<&'a [u8]> {
        if !key.check(p, pair.reverse()) {
            return None;
        }
        self.expire(now);
        if p[8] & REPLY != 0 {
            let s = self
                .pending
                .iter_mut()
                .find(|s| s.nonce == p[16..32] && s.len == p.len() && s.response.is_none())?;
            let elapsed = now.duration_since(s.at);
            if elapsed > DEAD || self.last_sent.is_some_and(|t| s.at <= t) {
                return None;
            }
            s.response = Some(elapsed.as_micros().max(1) as u32);
            self.last = Some(now);
            self.last_sent = Some(s.at);
            if p.len() == LARGE {
                self.sized = Some(now);
            }
            self.peer_ready = p[8] & READY != 0;
            self.chosen = p[8] & CHOSEN != 0;
            return None;
        }
        if self
            .answered
            .is_some_and(|t| now.duration_since(t) < Duration::from_millis(24))
        {
            return None;
        }
        self.answered = Some(now);
        let mut flags = REPLY;
        if self.local(now).is_some() {
            flags |= READY;
        }
        if selected && key.host {
            flags |= CHOSEN;
        }
        let reply = &mut out[..p.len()];
        reply.fill(0);
        reply[16..32].copy_from_slice(&p[16..32]);
        key.sign(reply, pair, flags);
        Some(reply)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mismatched_context_wrong_direction_stale_and_duplicate_answers_never_select_a_route() {
        let host = Proof::new(&[7; 32], true);
        let viewer = Proof::new(&[7; 32], false);
        let other = Proof::new(&[8; 32], false);
        let p = Pair {
            local: 2,
            remote: 1,
        };
        let mut a = History::default();
        let mut b = History::default();
        let mut send = [0; LARGE];
        let mut receive = [0; LARGE];
        let mut extra = [0; LARGE];
        let t = Instant::now();
        let ask = a.request(&host, p, t, true, &mut send).unwrap();
        assert_eq!(ask.len(), SMALL);
        assert!(b
            .incoming(&other, p.reverse(), ask, t, false, &mut receive)
            .is_none());
        assert!(b
            .incoming(&viewer, p, ask, t, false, &mut receive)
            .is_none());
        assert!(b
            .incoming(&host, p.reverse(), ask, t, false, &mut receive)
            .is_none());
        let mut corrupt = ask.to_vec();
        corrupt[31] ^= 33;
        assert!(b
            .incoming(&viewer, p.reverse(), &corrupt, t, false, &mut receive)
            .is_none());
        let reply = b
            .incoming(&viewer, p.reverse(), ask, t, false, &mut receive)
            .unwrap();
        assert_eq!(reply.len(), ask.len());
        let mut wrong = a.pending.front().unwrap().nonce;
        wrong[0] ^= 1;
        let mut bad = reply.to_vec();
        bad[16..32].copy_from_slice(&wrong);
        viewer.sign(&mut bad, p.reverse(), REPLY | READY | CHOSEN);
        a.incoming(&host, p, &bad, t, false, &mut extra);
        assert!(a.last.is_none());
        let first = t + Duration::from_millis(20);
        a.incoming(&host, p, reply, first, false, &mut extra);
        assert_eq!(a.last, Some(first));
        a.incoming(
            &host,
            p,
            reply,
            t + Duration::from_millis(50),
            false,
            &mut extra,
        );
        assert_eq!(a.last, Some(first));
        let ask = a.request(&host, p, first, true, &mut send).unwrap();
        assert_eq!(ask.len(), LARGE);
        let reply = b
            .incoming(
                &viewer,
                p.reverse(),
                ask,
                t + Duration::from_millis(60),
                false,
                &mut receive,
            )
            .unwrap();
        a.incoming(
            &host,
            p,
            reply,
            t + Duration::from_secs(1),
            false,
            &mut extra,
        );
        assert!(a.sized.is_none());
        assert!(a.quality(first).is_none());
    }
    #[test]
    fn a_pause_requires_new_samples_and_another_large_reply() {
        let now = Instant::now();
        let h = Proof::new(&[4; 32], true);
        let v = Proof::new(&[4; 32], false);
        let p = Pair {
            local: 2,
            remote: 1,
        };
        let mut a = History::default();
        let mut wire = [0; LARGE];
        let mut out = [0; LARGE];
        for ms in [0, 50, 100, 1300, 1350, 1400] {
            let t = now + Duration::from_millis(ms);
            let mut response = a.request(&h, p, t, false, &mut wire).unwrap().to_vec();
            if ms == 1350 {
                assert_eq!(response.len(), LARGE);
            }
            v.sign(&mut response, p.reverse(), REPLY | READY);
            a.incoming(&h, p, &response, t, false, &mut out);
            assert_eq!(a.quality(t).is_some(), matches!(ms, 100 | 1400), "t={ms}");
        }
    }
    #[test]
    fn cold_probes_are_evenly_spaced_and_retry_sooner_on_a_fallback() {
        let proof = Proof::new(&[18; 32], true);
        let pair = Pair {
            local: 1,
            remote: 2,
        };
        for period in [45, 100] {
            for (fallback, interval) in [(false, 2000), (true, 500)] {
                let start = Instant::now();
                let mut history = History::default();
                let mut packet = [0; LARGE];
                let mut sent = Vec::new();
                for ms in (0..12000).step_by(period) {
                    let now = start + Duration::from_millis(ms);
                    if history.retry_due(now, fallback) {
                        let probe = history
                            .request(&proof, pair, now, false, &mut packet)
                            .unwrap();
                        assert_eq!(probe.len(), SMALL);
                        sent.push(ms);
                    }
                }
                assert_eq!(sent[0], 0);
                assert!(sent.len() <= if fallback { 24 } else { 6 });
                assert!(sent
                    .windows(2)
                    .all(|t| (interval..interval + period as u64).contains(&(t[1] - t[0]))));
                assert!(12000 - sent.last().unwrap() <= interval + period as u64);
                let now = history.pending.back().unwrap().at + Duration::from_millis(20);
                assert!(!history.retry_due(now, fallback));
                history.answered = Some(now);
                assert!(history.retry_due(now, fallback));
            }
        }
    }

    #[test]
    fn one_lost_size_refresh_does_not_demote_a_healthy_udp_path() {
        let start = Instant::now();
        let h = Proof::new(&[7; 32], true);
        let v = Proof::new(&[7; 32], false);
        let pair = Pair {
            local: 1,
            remote: 2,
        };
        let mut path = History::default();
        let mut buf = [0; LARGE];
        let mut reply = [0; LARGE];
        let mut lost = false;
        let mut sent = 0;
        for i in 0..=600u64 {
            let now = start + Duration::from_millis(i * 100);
            if i > 4 {
                assert!(path.quality(now).is_some(), "lost route at {i}");
            }
            let mut packet = path
                .request(&h, pair, now, false, &mut buf)
                .unwrap()
                .to_vec();
            if packet.len() == LARGE {
                sent += 1;
                if i > 100 && !lost {
                    lost = true;
                    continue;
                }
            }
            v.sign(&mut packet, pair.reverse(), REPLY | READY);
            path.incoming(
                &h,
                pair,
                &packet,
                now + Duration::from_millis(2),
                false,
                &mut reply,
            );
        }
        assert!(lost && sent <= 7, "sent {sent} large probes per minute");
    }

    #[test]
    fn small_replies_alone_cannot_keep_a_broken_large_packet_path_alive() {
        let start = Instant::now();
        let h = Proof::new(&[8; 32], true);
        let v = Proof::new(&[8; 32], false);
        let pair = Pair {
            local: 1,
            remote: 2,
        };
        let mut path = History::default();
        let mut buf = [0; LARGE];
        let mut reply = [0; LARGE];
        let mut retries = 0;
        for i in 0..=700u64 {
            let now = start + Duration::from_millis(i * 45);
            if (570..650).contains(&i) {
                assert!(path.quality(now).is_none());
            }
            let mut packet = path
                .request(&h, pair, now, false, &mut buf)
                .unwrap()
                .to_vec();
            if (100..650).contains(&i) && packet.len() == LARGE {
                retries += 1;
                continue;
            }
            v.sign(&mut packet, pair.reverse(), REPLY | READY);
            path.incoming(&h, pair, &packet, now, false, &mut reply);
        }
        assert!((8..=14).contains(&retries));
        assert!(path
            .quality(start + Duration::from_millis(700 * 45))
            .is_some());
    }

    #[test]
    fn a_path_returning_after_a_minute_must_reprove_the_minimum_quic_size() {
        let t = Instant::now();
        let h = Proof::new(&[9; 32], true);
        let v = Proof::new(&[9; 32], false);
        let p = Pair {
            local: 1,
            remote: 1,
        };
        let mut a = History {
            sized: Some(t),
            ..Default::default()
        };
        let mut b = History::default();
        let mut x = [0; LARGE];
        let mut y = [0; LARGE];
        let recovered = t + Duration::from_secs(60);
        let small = a.request(&h, p, recovered, true, &mut x).unwrap();
        let r = b.incoming(&v, p, small, recovered, false, &mut y).unwrap();
        a.incoming(&h, p, r, recovered, false, &mut x);
        assert_eq!(
            a.request(&h, p, recovered + Duration::from_millis(300), false, &mut x)
                .unwrap()
                .len(),
            LARGE
        );
    }
}
