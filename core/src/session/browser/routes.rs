//! A verified HTTPS offer can negotiate two **paths** for the same grant.
//! Only the current ordered channel owns input. The other carries short
//! timing probes and, while preparing a switch, the same encoded keyframe.
//! Neither probing nor exchanging another SDP creates a new host session.
use std::time::{Duration, Instant};
mod progress;
use progress::Progress;

const DESCRIPTION_LIMIT: usize = 24 * 1024;
const FRAGMENT: usize = 244;

fn command(tag: &[u8; 4], serial: u32, value: u32) -> [u8; 12] {
    let mut data = [0; 12];
    data[..4].copy_from_slice(tag);
    data[4..8].copy_from_slice(&serial.to_be_bytes());
    data[8..].copy_from_slice(&value.to_be_bytes());
    data
}
fn words(data: &[u8]) -> Option<(u32, u32)> {
    if data.len() != 12 {
        return None;
    }
    Some((
        u32::from_be_bytes(data[4..8].try_into().ok()?),
        u32::from_be_bytes(data[8..].try_into().ok()?),
    ))
}

fn parts(tag: &[u8; 4], id: u32, sdp: &str) -> Vec<Vec<u8>> {
    if sdp.is_empty() || sdp.len() > DESCRIPTION_LIMIT || !sdp.is_ascii() {
        return Vec::new();
    }
    sdp.as_bytes()
        .chunks(FRAGMENT)
        .enumerate()
        .map(|(i, b)| {
            let range = ((i * FRAGMENT) as u32) << 16 | sdp.len() as u32;
            let mut packet = command(tag, id, range).to_vec();
            packet.extend_from_slice(b);
            packet
        })
        .collect()
}
struct Assembly {
    id: u32,
    size: usize,
    bytes: Vec<u8>,
}
impl Assembly {
    fn new(id: u32) -> Self {
        Self {
            id,
            size: 0,
            bytes: Vec::new(),
        }
    }
    fn push(&mut self, data: &[u8]) -> Option<String> {
        if !(13..=256).contains(&data.len()) || !data.starts_with(b"LUO1") || self.id == 0 {
            return None;
        }
        let (id, range) = words(&data[..12])?;
        let start = (range >> 16) as usize;
        let size = (range & 0xffff) as usize;
        let body = &data[12..];
        if id != self.id
            || size > DESCRIPTION_LIMIT
            || start != self.bytes.len()
            || self.size != 0 && size != self.size
            || start >= size
            || body.len() != (size - start).min(FRAGMENT)
            || !body.is_ascii()
        {
            return None;
        }
        self.size = size;
        self.bytes.extend_from_slice(body);
        if self.bytes.len() != size {
            return None;
        }
        self.id = 0;
        String::from_utf8(std::mem::take(&mut self.bytes)).ok()
    }
}

#[derive(Default)]
struct Probes {
    pending: Option<(u32, Instant)>,
    last: Option<Instant>,
    samples: [u32; 5],
    count: usize,
}
impl Probes {
    fn issue(&mut self, now: Instant, seq: u32) {
        self.pending = Some((seq, now));
    }
    fn echo(&mut self, now: Instant, seq: u32) -> bool {
        if let Some((serial, sent)) = self.pending {
            if serial != seq {
                return false;
            }
            self.pending = None;
            self.last = Some(now);
            self.samples[self.count % 5] =
                now.duration_since(sent).as_micros().clamp(1, 5_000_000) as u32;
            self.count += 1;
            return true;
        }
        false
    }
    fn fresh(&self, now: Instant) -> bool {
        self.last
            .is_some_and(|t| now.saturating_duration_since(t) < Duration::from_millis(2600))
    }
    fn us(&self) -> u32 {
        let mut a = self.samples;
        let count = self.count.min(a.len());
        a[..count].sort_unstable();
        a[count / 2]
    }
    fn live_us(&self, now: Instant) -> u32 {
        if self.fresh(now) {
            self.us()
        } else {
            0
        }
    }
}
fn prefer(current: &Probes, alternative: &Probes, direct: bool) -> bool {
    if current.count < 3 || alternative.count < 3 {
        return false;
    }
    let (a, b) = (current.us(), alternative.us());
    // Close ties favour a verified physical path. Return to the original
    // tunnel only for a material gain, or immediately if the path failed.
    if direct {
        b <= a + 2_000
    } else {
        b + 5_000.max(a / 8) < a
    }
}
fn retry_delay(failures: u8) -> Duration {
    Duration::from_secs((12u64 << failures.min(4)).min(120))
}
use crate::browser::rtc::{BrowserEvent, RtcPeer};
use crate::paths::Metrics;
use anyhow::{bail, ensure, Result};
use std::{
    future::{pending, Future},
    net::IpAddr,
    pin::Pin,
};

#[derive(Copy, Clone)]
pub(super) struct Endpoints {
    pub local: IpAddr,
    pub remote: IpAddr,
    pub audio: bool,
}
impl Endpoints {
    async fn build(self, raw: String, direct: bool) -> Result<(Box<RtcPeer>, String)> {
        let (peer, sdp) = if direct {
            RtcPeer::direct(&raw, self.audio, self.local, self.remote).await?
        } else {
            RtcPeer::accept(&raw, self.local, self.remote, self.audio)?
        };
        Ok((Box::new(peer), sdp))
    }
}
struct Path {
    rtc: Box<RtcPeer>,
    direct: bool,
    created: Instant,
    connected: Option<Instant>,
    probes: Probes,
}
impl Path {
    fn new(rtc: Box<RtcPeer>, direct: bool) -> Self {
        Self {
            rtc,
            direct,
            created: Instant::now(),
            connected: None,
            probes: Probes::default(),
        }
    }
    fn live(&self) -> bool {
        self.connected.is_some()
    }
    fn ping(&mut self, now: Instant, seq: u32) -> Result<()> {
        if self.live()
            && self
                .probes
                .pending
                .is_none_or(|(_, sent)| now.duration_since(sent) >= Duration::from_secs(2))
        {
            self.rtc.send(&command(b"LUE1", seq, 0))?;
            self.probes.issue(now, seq);
        }
        Ok(())
    }
    fn stale(&self, now: Instant) -> bool {
        let threshold = if self.probes.count < 3 {
            Duration::from_millis(2600)
        } else {
            Duration::from_micros((self.probes.us() as u64 * 5).clamp(1_350_000, 2_600_000))
        };
        self.connected.is_some_and(|at| {
            now.saturating_duration_since(self.probes.last.unwrap_or(at)) >= threshold
        })
    }
    fn verified(&self, now: Instant) -> bool {
        self.live() && !self.stale(now) && self.probes.fresh(now)
    }
}
struct Switch {
    id: u32,
    until: Instant,
    key_sent: bool,
}
type Build = Pin<Box<dyn Future<Output = Result<(Box<RtcPeer>, String)>> + Send>>;
struct Negotiation {
    id: u32,
    until: Instant,
    data: Assembly,
    build: Option<Build>,
}
enum Step {
    Active(Result<BrowserEvent>),
    Spare(Result<BrowserEvent>),
    Built(Result<(Box<RtcPeer>, String)>),
    Tick,
}
pub(super) struct Routes {
    current: Path,
    spare: Option<Path>,
    endpoints: Option<Endpoints>,
    swap: Option<Switch>,
    negotiation: Option<Negotiation>,
    serial: u32,
    due: Instant,
    retry: Instant,
    failures: u8,
    settle: Instant,
    rescue_after: Instant,
    changes: u32,
    changed: Option<bool>,
    directory: Option<Vec<u8>>,
    presented: bool,
    progress: Progress,
    last_route: u32,
}

impl Routes {
    pub fn new(
        primary: Box<RtcPeer>,
        second: Option<Box<RtcPeer>>,
        endpoints: Option<Endpoints>,
    ) -> Self {
        let now = Instant::now();
        Self {
            current: Path::new(primary, false),
            spare: second.map(|rtc| Path::new(rtc, true)),
            endpoints,
            swap: None,
            negotiation: None,
            serial: 0,
            due: now,
            retry: now + retry_delay(0),
            failures: 0,
            settle: now,
            rescue_after: now,
            changes: 0,
            changed: None,
            directory: None,
            presented: false,
            progress: Progress::default(),
            last_route: 0,
        }
    }
    pub fn active(&mut self) -> &mut RtcPeer {
        &mut self.current.rtc
    }
    pub fn writable(&self) -> bool {
        self.current.rtc.writable()
    }
    pub fn changed(&mut self) -> Option<bool> {
        self.changed.take()
    }
    fn id(&mut self) -> u32 {
        self.serial = self.serial.wrapping_add(1).max(1);
        self.serial
    }
    pub fn report(&self, metrics: &Metrics) {
        if self.endpoints.is_none() {
            return;
        }
        let now = Instant::now();
        let spare = self.spare.as_ref().filter(|p| p.verified(now));
        let origin = if self.current.direct {
            spare.map_or(0, |p| p.probes.us())
        } else {
            self.current.probes.live_us(now)
        };
        metrics.web(
            self.current.rtc.direct_kind(),
            1 + u32::from(spare.is_some()),
            self.changes,
            origin,
            self.current.probes.live_us(now),
        );
    }
    fn notify(&mut self, forced: bool) -> Result<()> {
        if self.endpoints.is_none() {
            return Ok(());
        }
        let kind = self.current.rtc.direct_kind();
        self.last_route = kind;
        let cmd = command(b"LUA1", self.id(), kind | if forced { 0x100 } else { 0 });
        self.current.rtc.send(&cmd)?;
        if let Some(data) = &self.directory {
            self.current.rtc.send(data)?;
        }
        Ok(())
    }
    // Either path can establish the session. A VPN which only delivers
    // HTTPS must not prevent the independent UDP attempt from succeeding.
    pub async fn start(&mut self) -> Result<()> {
        loop {
            let (spare, result) = if let Some(other) = &mut self.spare {
                tokio::select! {
                    result=other.rtc.next()=>(true,result),
                    result=self.current.rtc.next()=>(false,result),
                }
            } else {
                (false, self.current.rtc.next().await)
            };
            match result {
                Ok(BrowserEvent::Connected) => {
                    if spare {
                        std::mem::swap(&mut self.current, self.spare.as_mut().unwrap());
                    }
                    self.current.connected = Some(Instant::now());
                    return self.notify(false);
                }
                Ok(BrowserEvent::Closed) | Err(_) => {
                    let Some(other) = self.spare.take() else {
                        bail!("浏览器未连接")
                    };
                    if !spare {
                        self.current = other;
                    }
                }
                _ => {}
            }
        }
    }
    // A lost alternative never ends the active session. Drop its sockets,
    // retain a single retry timer and request a fresh, one-use SDP later.
    fn postpone(&mut self, now: Instant) {
        self.spare = None;
        self.swap = None;
        self.negotiation = None;
        self.retry = now + retry_delay(self.failures);
        self.failures = self.failures.saturating_add(1);
    }
    fn cancel_switch(&mut self, now: Instant) -> Result<()> {
        if let Some(swap) = self.swap.take() {
            if let Some(p) = &mut self.spare {
                p.rtc.clear_media();
            }
            self.current.rtc.send(&command(b"LUX1", swap.id, 0))?;
            self.settle = now + Duration::from_secs(12);
        }
        Ok(())
    }
    fn promote(&mut self, forced: bool) -> Result<()> {
        let now = Instant::now();
        let Some(new) = self.spare.take().filter(|p| p.live()) else {
            bail!("网页备用线路未就绪")
        };
        let mut old = std::mem::replace(&mut self.current, new);
        if forced {
            self.postpone(now);
        } else {
            old.rtc.clear_media();
            self.spare = Some(old);
        }
        self.progress = Progress::default();
        self.swap = None;
        self.changed = Some(forced);
        self.changes = self.changes.saturating_add(1);
        self.settle = now + Duration::from_secs(9);
        self.notify(forced)
    }
    fn recover(&mut self) -> Result<bool> {
        if self
            .spare
            .as_ref()
            .is_some_and(|p| p.verified(Instant::now()))
        {
            self.promote(true)?;
            Ok(true)
        } else {
            Ok(false)
        }
    }
    fn tick(&mut self) -> Result<bool> {
        let now = Instant::now();
        let serial = self.id();
        self.due = now
            + if self.spare.as_ref().is_some_and(Path::live) {
                Duration::from_millis(360)
            } else {
                Duration::from_millis(900)
            };
        if self.swap.as_ref().is_some_and(|s| now >= s.until) {
            self.cancel_switch(now)?;
        }
        if self.current.ping(now, serial).is_err() {
            ensure!(self.recover()?, "网页通道不可用");
            return Ok(true);
        }
        let route = self.current.rtc.direct_kind();
        if route != self.last_route {
            self.current.rtc.send(&command(b"LUI1", serial, route))?;
            self.last_route = route;
        }
        if self.negotiation.as_ref().is_some_and(|n| now >= n.until) {
            self.postpone(now);
        }
        if let Some(other) = &mut self.spare {
            if other.ping(now, serial).is_err()
                || !other.live() && now.duration_since(other.created) > Duration::from_secs(10)
                || other.live() && other.stale(now) && self.current.verified(now)
            {
                self.cancel_switch(now)?;
                self.postpone(now);
            } else if other.verified(now) {
                if self.current.stale(now) {
                    self.promote(true)?;
                    return Ok(true);
                }
                let rescue = self.progress.stalled(now) && now >= self.rescue_after;
                if self.swap.is_none()
                    && self.current.probes.fresh(now)
                    && (rescue
                        || (self.presented
                            && now >= self.settle
                            && prefer(&self.current.probes, &other.probes, other.direct)))
                {
                    let id = self.id();
                    if self
                        .spare
                        .as_mut()
                        .unwrap()
                        .rtc
                        .send(&command(b"LUW1", id, u32::from(rescue)))
                        .is_ok()
                    {
                        self.rescue_after = now + Duration::from_millis(2600);
                        self.swap = Some(Switch {
                            id,
                            until: now + Duration::from_secs(3),
                            key_sent: false,
                        });
                        return Ok(true);
                    }
                    self.postpone(now);
                }
            }
        } else if now >= self.retry && self.negotiation.is_none() && self.current.probes.fresh(now)
        {
            let id = self.id();
            self.negotiation = Some(Negotiation {
                id,
                until: now + Duration::from_secs(7),
                data: Assembly::new(id),
                build: None,
            });
            self.current
                .rtc
                .send(&command(b"LUQ1", id, u32::from(!self.current.direct)))?;
        }
        Ok(false)
    }
    // Only the old, ordered input stream can commit a prepared path. Its
    // last input is already delivered before this barrier. A failed stream
    // instead releases held keys and buttons on the host.
    fn control(&mut self, data: &[u8]) -> Result<bool> {
        if let Some((id, value)) = words(data) {
            match &data[..4] {
                b"LUE1" => {
                    let now = Instant::now();
                    if self.current.probes.echo(now, id) && self.progress.sample(value, now) {
                        self.current.rtc.send(&command(b"LUH1", id, value))?;
                        return Ok(true);
                    }
                }
                b"LUV1" => self.presented = true,
                b"LUR1" if self.swap.as_ref().is_some_and(|s| s.id == id && s.key_sent) => {
                    let now = Instant::now();
                    if self.swap.as_ref().is_none_or(|s| now >= s.until)
                        || self.spare.as_ref().is_none_or(|p| !p.verified(now))
                    {
                        self.cancel_switch(now)?;
                        return Ok(false);
                    }
                    self.promote(false)?;
                    return Ok(true);
                }
                b"LUN1" if self.negotiation.as_ref().is_some_and(|n| n.id == id) => {
                    self.postpone(Instant::now())
                }
                b"LUX1" if self.swap.as_ref().is_some_and(|s| s.id == id) => {
                    self.cancel_switch(Instant::now())?
                }
                _ => {}
            }
        } else if let (Some(n), Some(endpoints)) = (&mut self.negotiation, self.endpoints) {
            if let Some(offer) = n.data.push(data) {
                n.build = Some(Box::pin(endpoints.build(offer, !self.current.direct)));
            }
        }
        Ok(false)
    }
    fn built(&mut self, result: Result<(Box<RtcPeer>, String)>) -> Result<()> {
        let Some(n) = self.negotiation.take() else {
            return Ok(());
        };
        if let Ok((rtc, sdp)) = result {
            let messages = parts(b"LUS1", n.id, &sdp);
            if !messages.is_empty() && Instant::now() < n.until {
                for message in messages {
                    self.current.rtc.send(&message)?;
                }
                self.spare = Some(Path::new(rtc, !self.current.direct));
                return Ok(());
            }
        }
        self.current.rtc.send(&command(b"LUN1", n.id, 0))?;
        self.postpone(Instant::now());
        Ok(())
    }
    fn spare_event(&mut self, event: Result<BrowserEvent>) -> Result<()> {
        let now = Instant::now();
        match event {
            Ok(BrowserEvent::Connected) => {
                if let Some(p) = &mut self.spare {
                    p.connected = Some(now);
                    self.due = now;
                }
            }
            Ok(BrowserEvent::Input(b)) if b.starts_with(b"LUE1") => {
                if let (Some(p), Some((seq, _))) = (&mut self.spare, words(&b)) {
                    p.probes.echo(now, seq);
                    if p.probes.count >= 3 {
                        self.failures = 0;
                    }
                }
            }
            Ok(BrowserEvent::Closed) | Err(_) => {
                self.cancel_switch(now)?;
                self.postpone(now);
            }
            // Never accept user input, a screen switch, BYE or an SDP
            // command from a standby peer.
            _ => {}
        }
        Ok(())
    }
    pub async fn next(&mut self) -> Result<BrowserEvent> {
        if self.endpoints.is_none() {
            return self.current.rtc.next().await;
        }
        loop {
            let step = tokio::select! {
                result=self.current.rtc.next()=>Step::Active(result),
                result=async{match &mut self.spare{
                    Some(p)=>p.rtc.next().await,
                    None=>pending().await
                }}=>Step::Spare(result),
                result=async{match self.negotiation.as_mut().and_then(|n|n.build.as_mut()){
                    Some(job)=>job.await,
                    None=>pending().await
                }}=>Step::Built(result),
                _=tokio::time::sleep_until(self.due.into())=>Step::Tick,
            };
            match step {
                Step::Active(Ok(BrowserEvent::Input(data))) if data.starts_with(b"LU") => {
                    if self.control(&data)? {
                        return Ok(BrowserEvent::Keyframe);
                    }
                }
                Step::Active(result @ (Err(_) | Ok(BrowserEvent::Closed))) => {
                    if self.recover()? {
                        return Ok(BrowserEvent::Keyframe);
                    }
                    return result;
                }
                Step::Active(e) => return e,
                Step::Spare(e) => self.spare_event(e)?,
                Step::Built(result) => self.built(result)?,
                Step::Tick => {
                    if self.tick()? {
                        return Ok(BrowserEvent::Keyframe);
                    }
                }
            }
        }
    }
    pub fn send(&mut self, data: &[u8]) -> Result<()> {
        if data.starts_with(b"LDS1") {
            self.progress = Progress::default();
            self.cancel_switch(Instant::now())?;
            self.directory = Some(data.to_vec());
            self.settle = Instant::now() + Duration::from_millis(1300);
        }
        if data == b"BYE" {
            self.swap = None;
            self.negotiation = None;
            self.spare = None;
        }
        self.current.rtc.send(data)
    }
    pub fn video(&mut self, data: &[u8], key: bool, rate: u32) -> Result<()> {
        self.current.rtc.video(data, key, rate)?;
        if self.endpoints.is_some() {
            self.progress.sent(Instant::now());
        }
        // A single additional IDR is enough to verify decode. Never block or
        // duplicate a continuous video stream merely to compare networks.
        if let (Some(s), Some(other)) = (&mut self.swap, &mut self.spare) {
            if key && !s.key_sent && other.rtc.writable() {
                if other.rtc.video(data, true, rate).is_ok() {
                    s.key_sent = true;
                } else {
                    self.cancel_switch(Instant::now())?;
                    self.postpone(Instant::now());
                }
            }
        }
        Ok(())
    }
}
#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_current_ordered_description_can_build_an_alternate() {
        let mut fragments = Assembly::new(17);
        let payload = "v=0\r\n".repeat(801);
        let packets = parts(b"LUO1", 17, &payload);
        assert!(packets.len() > 3 && packets.iter().all(|v| v.len() <= 256));
        assert!(fragments.push(&packets[1]).is_none());
        assert!(fragments.push(&parts(b"LUO1", 18, &payload)[0]).is_none());
        let mut giant = packets[0].clone();
        giant[10..12].copy_from_slice(&65535u16.to_be_bytes());
        assert!(fragments.push(&giant).is_none());
        assert!(fragments.push(&packets[0]).is_none());
        assert!(fragments.push(&packets[0]).is_none());
        for b in &packets[1..packets.len() - 1] {
            assert!(fragments.push(b).is_none());
        }
        assert_eq!(
            fragments.push(packets.last().unwrap()).as_deref(),
            Some(payload.as_str())
        );
        assert!(fragments.push(packets.last().unwrap()).is_none());
        assert!(parts(b"LUO1", 1, &"x".repeat(DESCRIPTION_LIMIT + 1)).is_empty());
    }

    #[test]
    fn full_ice_needs_sustained_advantage_or_a_close_tie_and_late_echoes_are_ignored() {
        let now = Instant::now();
        let mut a = Probes::default();
        let mut b = Probes::default();
        assert!(!prefer(&a, &b, true));
        let measure = |a: &mut Probes, ms: u64, seq: u32| {
            a.issue(now, seq);
            a.echo(now + Duration::from_millis(ms), seq - 1);
            a.echo(now + Duration::from_millis(ms), seq);
            a.echo(now + Duration::from_secs(1), seq);
        };
        for i in 1..=3 {
            measure(&mut a, 29, i);
            measure(&mut b, 30, i);
        }
        assert_eq!(a.us(), 29000);
        assert!(prefer(&a, &b, true));
        assert!(!prefer(&b, &a, false));
        measure(&mut a, 1, 4);
        assert!(!prefer(&b, &a, false));
        for i in 5..=7 {
            measure(&mut a, 6, i);
        }
        assert!(prefer(&b, &a, false));
        assert!(a.fresh(now + Duration::from_secs(1)));
        assert!(!a.fresh(now + Duration::from_secs(7)));
    }

    #[test]
    fn corrupt_or_old_control_packets_never_authorize_a_switch() {
        assert_eq!(words(b"LUR1"), None);
        assert_eq!(words(&command(b"LUR1", 17, 3)), Some((17, 3)));
        assert_eq!(words(&[0; 13]), None);
        assert!(retry_delay(20) >= Duration::from_secs(60));
        assert!(retry_delay(200) < Duration::from_secs(180));
    }
}
