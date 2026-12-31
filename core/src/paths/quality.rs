//! Smooth the path decision, not the picture. One missed packet, a single
//! very low RTT or small changes around a tie should not cause a route flip.
use std::time::{Duration, Instant};

#[derive(Clone, Copy, Debug)]
pub(super) struct Quality {
    pub(super) rtt: u32, // microseconds
    cost: u32,
    // Send time of the newest request with an authenticated reply. Unlike
    // the clock tick, it changes only when a new nonce has been verified.
    sent: Instant,
}

pub(super) const WINDOW: usize = 7;

pub(super) fn measured(samples: &[u32], lost: usize, sent: Instant) -> Option<Quality> {
    let n = samples.len();
    if !(3..=WINDOW).contains(&n) || lost * 2 >= n {
        return None;
    }
    let mut sorted = [0; WINDOW];
    sorted[..n].copy_from_slice(samples);
    sorted[..n].sort_unstable();
    let rtt = sorted[n / 2];
    // Penalise spread and missing replies in the same units as median RTT.
    let jitter = sorted[3 * n / 4] - sorted[n / 4];
    let cost = rtt
        .saturating_add(jitter / 2)
        .saturating_add(lost as u32 * 16_000);
    Some(Quality { rtt, cost, sent })
}

// A separately punched path takes precedence within the timing noise
// of the rendezvous route. Among candidates prefer the lowest measured cost.
pub(super) fn from_entry(samples: &[Option<Quality>]) -> usize {
    let Some((score, index)) = samples
        .iter()
        .enumerate()
        .skip(1)
        .filter_map(|(i, q)| Some((q.as_ref()?.cost, i)))
        .min()
    else {
        return 0;
    };
    if samples[0].is_none_or(|entry| score <= entry.cost.saturating_add(500)) {
        index
    } else {
        0
    }
}
pub(super) fn choose(current: usize, samples: &[Option<Quality>], hold: bool) -> usize {
    let best = samples
        .iter()
        .enumerate()
        .filter_map(|(i, q)| Some((q.as_ref()?.cost, i)))
        .min();
    let Some((cost, next)) = best else {
        return 0;
    };
    let Some(Some(now)) = samples.get(current) else {
        return next;
    };
    // Hysteresis matters especially for two very close Wi-Fi/Ethernet links.
    let margin = (now.cost / 8).max(500);
    if !hold && cost.saturating_add(margin) < now.cost {
        next
    } else {
        current
    }
}

#[derive(Default)]
pub(super) struct Election(Option<Lead>);
struct Lead {
    candidate: usize,
    since: Instant,
    strong_since: Option<Instant>,
    last: [Instant; 2],
    votes: u8,
}

impl Election {
    pub fn reset(&mut self) {
        self.0 = None;
    }
    // Healthy routes change only after a sustained advantage. A failed
    // route or a fallback superseded by direct UDP is already excluded by
    // the caller and leaves immediately, even during the cooldown.
    pub fn poll(
        &mut self,
        current: usize,
        samples: &mut [Option<Quality>],
        held: bool,
        same_overlay: impl Fn(usize) -> bool,
    ) -> usize {
        let Some(base) = samples[current] else {
            self.reset();
            return choose(current, samples, false);
        };
        // A second port on one tunnel is a useful backup, but small
        // differences in its idle RTT or jitter do not prove a faster path.
        for (i, s) in samples.iter_mut().enumerate() {
            if i != current
                && same_overlay(i)
                && s.is_some_and(|q| {
                    q.rtt.saturating_add((base.rtt / 4).max(4000)) >= base.rtt
                        || q.cost.saturating_add((base.cost / 4).max(4000)) >= base.cost
                })
            {
                *s = None;
            }
        }
        let candidate = choose(current, samples, false);
        if candidate == current {
            self.reset();
            return current;
        }
        let rival = samples[candidate].unwrap();
        let same = same_overlay(candidate);
        let major = !same
            && rival.rtt <= base.rtt / 2
            && rival.cost <= base.cost / 2
            && base.rtt.saturating_sub(rival.rtt) >= 3500;
        let observed = [base.sent, rival.sent];
        let newest = base.sent.max(rival.sent);
        let Some(lead) = self.0.as_mut().filter(|lead| lead.candidate == candidate) else {
            self.0 = Some(Lead {
                candidate,
                since: newest,
                strong_since: major.then_some(newest),
                last: observed,
                votes: 1,
            });
            return current;
        };
        if !major {
            lead.strong_since = None;
        }
        // Backup paths are sampled less often. Do not count an old answer
        // again when a new tick or a reply on just one route wakes us.
        if base.sent <= lead.last[0] || rival.sent <= lead.last[1] {
            return current;
        }
        lead.last = observed;
        lead.votes = lead.votes.saturating_add(1);
        // The idle route normally answers every 360–400 ms. A large
        // improvement in BOTH median and loss-adjusted cost can qualify
        // within one such interval. Repeated reads of a single reply, or
        // a burst of warmup packets, cannot meet the time requirement.
        let oldest = base.sent.min(rival.sent);
        let accelerated = major
            && oldest.saturating_duration_since(*lead.strong_since.get_or_insert(newest))
                >= Duration::from_millis(300);
        let (votes, span_ms) = if same { (5, 1250) } else { (3, 600) };
        let sustained = lead.votes >= votes
            && oldest.saturating_duration_since(lead.since) >= Duration::from_millis(span_ms);
        if accelerated || (!held && sustained) {
            self.reset();
            candidate
        } else {
            current
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn measured(samples: &[u32], lost: usize) -> Option<Quality> {
        super::measured(samples, lost, Instant::now())
    }
    fn good(rtt: u32) -> Option<Quality> {
        measured(&[rtt; 5], 0)
    }
    #[test]
    fn slow_tunnel_loses_to_consistently_faster_direct_path() {
        assert_eq!(
            choose(0, &[good(25_000), good(2_100), good(7_400)], false),
            1
        );
        assert_eq!(
            choose(1, &[good(1_200), good(11_000), good(7_000)], false),
            0
        );
        assert_eq!(
            choose(1, &[good(39_000), good(18_000), good(2_000)], false),
            2
        );
    }
    #[test]
    fn noisy_ties_and_unanswered_pings_never_win() {
        assert_eq!(choose(0, &[good(4_100), good(3_990), None], false), 0);
        assert_eq!(choose(1, &[good(8_900), good(9_150)], false), 1);
        assert_eq!(
            choose(0, &[good(13_000), measured(&[100, 200, 300], 3)], false),
            0
        );
        assert_eq!(choose(0, &[good(13_000), measured(&[20, 40], 0)], false), 0);
        assert_eq!(
            choose(
                0,
                &[
                    good(13_000),
                    measured(&[1, 12_000, 9_000, 46_000, 79_000], 0)
                ],
                false
            ),
            0
        );
        assert_eq!(measured(&[1, 10_000, 11_000], 0).unwrap().rtt, 10_000);
    }
    #[test]
    fn hold_down_does_not_delay_a_dead_path() {
        assert_eq!(choose(1, &[good(3_000), good(45_000)], true), 1);
        assert_eq!(choose(1, &[good(3_000), None], true), 0);
        assert_eq!(choose(1, &[None, None, good(7_000)], true), 2);
        assert_eq!(choose(2, &[None, None, None], false), 0);
    }

    #[test]
    fn multiple_ticks_and_one_sided_updates_do_not_count_as_fresh_comparisons() {
        let mut election = Election::default();
        let t = Instant::now();
        let mut compare = |a, b| {
            let reading = |rtt, ms| super::measured(&[rtt; 7], 0, t + Duration::from_millis(ms));
            election.poll(
                0,
                &mut [reading(12_000, a), reading(8_000, b)],
                false,
                |_| false,
            )
        };
        for ms in (0..=640).step_by(40) {
            assert_eq!(compare(ms, 0), 0);
        }
        assert_eq!(compare(680, 680), 0);
        for ms in (720..=1080).step_by(40) {
            assert_eq!(compare(680, ms), 0);
        }
        assert_eq!(compare(1120, 1120), 1);
    }
    #[test]
    fn the_fastest_path_still_needs_confirmation_over_time() {
        let mut election = Election::default();
        let t = Instant::now();
        let mut compare = |ms| {
            let at = t + Duration::from_millis(ms);
            election.poll(
                0,
                &mut [
                    super::measured(&[20_000; 5], 0, at),
                    super::measured(&[1_000; 5], 0, at),
                ],
                true,
                |_| false,
            )
        };
        for ms in [0, 45, 90, 135, 180, 225, 270] {
            assert_eq!(compare(ms), 0);
        }
        assert_eq!(compare(360), 1);
    }
    #[test]
    fn same_overlay_requires_a_continuous_large_lead_in_both_latency_and_cost() {
        let mut election = Election::default();
        let t = Instant::now();
        let mut compare = |ms, rtt| {
            let at = t + Duration::from_millis(ms);
            election.poll(
                0,
                &mut [
                    super::measured(&[rtt; 5], 1, at),
                    super::measured(&[9_000; 5], 0, at),
                ],
                false,
                |_| true,
            )
        };
        for ms in [0, 360, 720, 1080] {
            assert_eq!(compare(ms, 22_000), 0);
        }
        // A healthy median despite a missed packet breaks the streak.
        assert_eq!(compare(1440, 11_000), 0);
        for ms in [1800, 2160, 2520, 2880] {
            assert_eq!(compare(ms, 22_000), 0);
        }
        assert_eq!(compare(3240, 22_000), 1);
    }
    #[test]
    fn one_large_confirmation_cannot_borrow_an_earlier_small_lead() {
        let mut election = Election::default();
        let t = Instant::now();
        let mut compare = |ms, rtt| {
            let at = t + Duration::from_millis(ms);
            election.poll(
                0,
                &mut [
                    super::measured(&[12_000; 5], 0, at),
                    super::measured(&[rtt; 5], 0, at),
                ],
                true,
                |_| false,
            )
        };
        assert_eq!(compare(0, 9_000), 0);
        assert_eq!(compare(360, 2_000), 0);
        assert_eq!(compare(720, 9_000), 0);
        assert_eq!(compare(1080, 2_000), 0);
        assert_eq!(compare(1440, 2_000), 1);
    }
}
