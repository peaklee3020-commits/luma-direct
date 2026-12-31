//! A second, independently authenticated full-ICE connection. It has no
//! access to the primary peer's sockets, credentials, or input authority.
use super::*;
use crate::paths::{web_ports, web_public, WebPort};
use std::{future::poll_fn, io, net::SocketAddr, task::Poll};
use tokio::io::ReadBuf;

#[cfg(test)]
#[path = "direct_tests.rs"]
mod tests;

const HINTS: usize = 2;
const INITIAL_CHECKS: usize = 3;
const CHECK_WINDOW: Duration = Duration::from_secs(4);
const PAIRS_PER_PORT: usize = 6;
const TRANSACTIONS: usize = 8;

impl RtcPeer {
    /// Only called for a second offer received under the active browser grant.
    pub(crate) async fn direct(
        raw: &str,
        audio: bool,
        base_local: IpAddr,
        base_remote: IpAddr,
    ) -> Result<(Self, String)> {
        let offer = offer::parse(raw, audio)?;
        let sockets = web_ports(base_local, base_remote).await?;
        ensure!((1..=2).contains(&sockets.len()), "网页直连端口不可用");
        let hints = if sockets.iter().any(|p| p.mapped.is_some()) {
            public_hints(raw, &sockets)
        } else {
            vec![]
        };
        let ports = sockets
            .into_iter()
            .map(|web| Port::alternative(web, &hints))
            .collect::<Result<_>>()?;
        Self::build(offer, ports, hints)
    }

    pub(crate) fn direct_kind(&self) -> u32 {
        if self.connected && self.channel.is_some() && !self.closing {
            self.route
        } else {
            0
        }
    }
}

// A public endpoint is an unverified hint, not a media destination. Parse
// only the ICE fields we need. No hostnames, mDNS lookups, TCP or TURN.
fn public_hints(raw: &str, sockets: &[WebPort]) -> Vec<SocketAddrV4> {
    let Some(ufrag) = raw.lines().find_map(|l| l.strip_prefix("a=ice-ufrag:")) else {
        return vec![];
    };
    let mut hints = Vec::new();
    for addr in raw.lines().filter_map(|l| public_hint(l, ufrag)) {
        if !hints.contains(&addr) && !sockets.iter().any(|p| p.mapped == Some(addr)) {
            hints.push(addr);
            if hints.len() == HINTS {
                break;
            }
        }
    }
    hints
}

fn public_hint(line: &str, ufrag: &str) -> Option<SocketAddrV4> {
    let mut f = line.strip_prefix("a=candidate:")?.split_ascii_whitespace();
    let foundation = f.next()?;
    if !(1..=32).contains(&foundation.len())
        || !foundation
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'+' | b'/'))
        || f.next()? != "1"
        || !f.next()?.eq_ignore_ascii_case("udp")
    {
        return None;
    }
    let (priority, ip, port) = (f.next()?, f.next()?, f.next()?);
    if !priority
        .bytes()
        .chain(port.bytes())
        .all(|c| c.is_ascii_digit())
        || !(1..=i32::MAX).contains(&priority.parse().ok()?)
    {
        return None;
    }
    let addr = SocketAddrV4::new(ip.parse().ok()?, port.parse().ok()?);
    if !web_public(addr) || f.next()? != "typ" || f.next()? != "srflx" {
        return None;
    }
    let (mut raddr, mut rport) = (false, false);
    while let Some(key) = f.next() {
        let value = f.next()?;
        match key {
            "ufrag" if value != ufrag => return None,
            "typ" | "tcptype" => return None,
            "raddr" if !raddr && value.parse::<Ipv4Addr>().is_ok() => raddr = true,
            "rport" if !rport && value.parse::<u16>().is_ok() => rport = true,
            "raddr" | "rport" => return None,
            _ => {}
        }
    }
    (raddr == rport).then_some(addr)
}

pub(super) struct Port {
    pub(super) local: SocketAddr,
    reader: Option<tokio::net::UdpSocket>,
    mode: Mode,
    reply_to: Option<(SocketAddr, [u8; 12])>,
}

enum Mode {
    Primary(UdpSocket, IpAddr),
    Direct(WebPort, Vec<Pair>),
}

struct Pair {
    addr: SocketAddrV4,
    kind: u32,
    // Set only after str0m validates a Binding request authenticated
    // using this connection's ICE credentials and emits its success.
    answered: bool,
    transactions: VecDeque<[u8; 12]>,
}

impl Pair {
    fn new(addr: SocketAddrV4, kind: u32) -> Self {
        Self {
            addr,
            kind,
            answered: false,
            transactions: VecDeque::new(),
        }
    }
}

// Envelope checks only. ICE username, message integrity, nomination and
// DTLS fingerprint verification remain the responsibility of str0m.
#[derive(PartialEq, Eq)]
enum Wire {
    Request([u8; 12]),
    Success([u8; 12]),
    Error([u8; 12]),
    Data,
    Invalid,
}

fn wire(bytes: &[u8]) -> Wire {
    if !matches!(bytes.first(), Some(0 | 1)) {
        return Wire::Data;
    }
    if !(20..=1200).contains(&bytes.len())
        || bytes[4..8] != [0x21, 0x12, 0xa4, 0x42]
        || !bytes.len().is_multiple_of(4)
        || u16::from_be_bytes([bytes[2], bytes[3]]) as usize + 20 != bytes.len()
    {
        return Wire::Invalid;
    }
    let id = bytes[8..20].try_into().unwrap();
    match (bytes[0], bytes[1]) {
        (0, 1) => Wire::Request(id),
        (1, 1) => Wire::Success(id),
        (1, 17) => Wire::Error(id),
        _ => Wire::Invalid,
    }
}

fn kind(web: &WebPort, addr: SocketAddrV4) -> Option<u32> {
    if addr.port() >= 1024 && web.allows_lan(*addr.ip()) {
        Some(1)
    } else if web.mapped.is_some_and(|own| own != addr) && web_public(addr) {
        Some(3)
    } else {
        None
    }
}

impl Port {
    pub(super) fn primary(socket: UdpSocket, remote: IpAddr) -> Result<Self> {
        Ok(Self {
            local: socket.local_addr()?,
            reader: None,
            mode: Mode::Primary(socket, remote),
            reply_to: None,
        })
    }

    fn alternative(web: WebPort, hints: &[SocketAddrV4]) -> Result<Self> {
        let pairs = hints
            .iter()
            .copied()
            .filter(|&addr| kind(&web, addr) == Some(3))
            .map(|addr| Pair::new(addr, 3))
            .collect();
        Ok(Self {
            local: web.socket.local_addr()?,
            reader: None,
            mode: Mode::Direct(web, pairs),
            reply_to: None,
        })
    }

    pub(super) fn direct(&self) -> bool {
        matches!(self.mode, Mode::Direct(..))
    }

    pub(super) fn mapped(&self) -> Option<SocketAddrV4> {
        match &self.mode {
            Mode::Primary(..) => None,
            Mode::Direct(web, _) => web.mapped,
        }
    }

    pub(super) fn socket(&self) -> &UdpSocket {
        match &self.mode {
            Mode::Primary(socket, _) => socket,
            Mode::Direct(web, _) => &web.socket,
        }
    }

    pub(super) fn register(&mut self) -> Result<()> {
        if self.reader.is_none() {
            self.reader = Some(tokio::net::UdpSocket::from_std(self.socket().try_clone()?)?);
        }
        Ok(())
    }

    // Round-robin across at most two sockets using the same inbox. Never
    // spawn a reader task or consume a second packet when a future is dropped.
    pub(super) async fn recv(
        ports: &[Self],
        first: usize,
        buf: &mut [u8],
    ) -> io::Result<(usize, usize, SocketAddr)> {
        poll_fn(|cx| {
            for offset in 0..ports.len() {
                let i = (first + offset) % ports.len();
                let mut out = ReadBuf::new(buf);
                let reader = ports[i].reader.as_ref().unwrap();
                if let Poll::Ready(result) = reader.poll_recv_from(cx, &mut out) {
                    return Poll::Ready(result.map(|source| (i, out.filled().len(), source)));
                }
            }
            Poll::Pending
        })
        .await
    }

    pub(super) fn incoming(&self, source: SocketAddr, bytes: &[u8], age: Duration) -> bool {
        let (web, pairs) = match &self.mode {
            Mode::Primary(_, remote) => return source.ip() == *remote,
            Mode::Direct(web, pairs) => (web, pairs),
        };
        let SocketAddr::V4(addr) = source else {
            return false;
        };
        let pair = pairs.iter().find(|p| p.addr == addr);
        match wire(bytes) {
            Wire::Request(_) => {
                pair.is_some()
                    || (age < START_TIMEOUT
                        && pairs.len() < PAIRS_PER_PORT
                        && kind(web, addr).is_some())
            }
            // A successful ICE transaction must return to its *own* socket
            // from its exact target. The agent also verifies integrity.
            Wire::Success(id) | Wire::Error(id) => {
                pair.is_some_and(|p| p.transactions.contains(&id))
            }
            Wire::Data => pair.is_some_and(|p| p.answered),
            Wire::Invalid => false,
        }
    }

    // Only the ICE stack may generate a reply, and only for the actual
    // request tuple. Never turn a candidate cross-product into a reply.
    pub(super) fn accepted(&mut self, source: SocketAddr, bytes: &[u8]) {
        if self.direct() {
            if let Wire::Request(id) = wire(bytes) {
                self.reply_to = Some((source, id));
            }
        }
    }

    pub(super) fn outgoing(&self, tx: &Transmit, age: Duration) -> Result<Option<u32>> {
        let (web, pairs) = match &self.mode {
            Mode::Primary(_, remote) => {
                ensure!(tx.destination.ip() == *remote, "浏览器直连地址发生变化");
                return Ok(Some(0));
            }
            Mode::Direct(web, pairs) => (web, pairs),
        };
        let SocketAddr::V4(addr) = tx.destination else {
            return Ok(None);
        };
        let pair = pairs.iter().find(|p| p.addr == addr);
        Ok(match wire(&tx.contents) {
            Wire::Request(_) => pair
                .filter(|p| {
                    p.answered || (age < CHECK_WINDOW && p.transactions.len() < INITIAL_CHECKS)
                })
                .map(|_| 0),
            Wire::Success(id) | Wire::Error(id) => (self.reply_to == Some((tx.destination, id))
                && (pair.is_some()
                    || (age < START_TIMEOUT
                        && pairs.len() < PAIRS_PER_PORT
                        && kind(web, addr).is_some())))
            .then_some(0),
            Wire::Data => pair.filter(|p| p.answered).map(|p| p.kind),
            Wire::Invalid => None,
        })
    }

    pub(super) fn sent(&mut self, tx: &Transmit) {
        let (Mode::Direct(web, pairs), SocketAddr::V4(addr)) = (&mut self.mode, tx.destination)
        else {
            return;
        };
        match wire(&tx.contents) {
            Wire::Request(id) => {
                if let Some(pair) = pairs.iter_mut().find(|p| p.addr == addr) {
                    if pair.transactions.len() == TRANSACTIONS {
                        pair.transactions.pop_front();
                    }
                    pair.transactions.push_back(id);
                }
            }
            Wire::Success(_) => {
                self.reply_to = None;
                if let Some(pair) = pairs.iter_mut().find(|p| p.addr == addr) {
                    pair.answered = true;
                } else if let Some(kind) = kind(web, addr) {
                    let mut pair = Pair::new(addr, kind);
                    pair.answered = true;
                    pairs.push(pair);
                }
            }
            Wire::Error(_) => self.reply_to = None,
            _ => {}
        }
    }
}
