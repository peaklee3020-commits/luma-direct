//! A wildcard LAN picker and an unrestricted responder receive on the same
//! UDP port. Whichever UI timer runs first must preserve the other one's
//! packets. Keep bounded, short-lived inboxes and no credential references.
use super::*;
use crate::presence::PACKET_LEN;
use socket2::{Domain, Protocol, Socket, Type};
use std::{
    collections::VecDeque,
    net::IpAddr,
    sync::{Mutex, Weak},
};

type Advert = (Ipv4Addr, [u8; 16], Instant);
type Question = (SocketAddr, Vec<u8>, Instant);

#[derive(Default)]
struct Inbox {
    adverts: VecDeque<Advert>,
    questions: VecDeque<Question>,
}

pub(super) struct Shared {
    pub udp: UdpSocket,
    inbox: Mutex<Inbox>,
}

static SHARED: Mutex<Weak<Shared>> = Mutex::new(Weak::new());

pub(super) fn socket(addr: SocketAddr) -> io::Result<UdpSocket> {
    let sock = Socket::new(Domain::for_address(addr), Type::DGRAM, Some(Protocol::UDP))?;
    if addr.is_ipv6() {
        sock.set_only_v6(true)?;
    } else {
        // A host limited to one IP still needs its own, exact unicast
        // binding alongside the wildcard LAN announcement receiver.
        sock.set_reuse_address(true)?;
    }
    sock.set_nonblocking(true)?;
    sock.bind(&addr.into())?;
    Ok(sock.into())
}

impl Shared {
    pub fn new(udp: UdpSocket) -> Self {
        Self {
            udp,
            inbox: Mutex::default(),
        }
    }

    pub fn open() -> io::Result<Arc<Self>> {
        Self::acquire(&SHARED, SocketAddr::from((Ipv4Addr::UNSPECIFIED, PORT)))
    }
    pub(super) fn acquire(
        registry: &Mutex<Weak<Shared>>,
        address: SocketAddr,
    ) -> io::Result<Arc<Self>> {
        let mut weak = registry.lock().unwrap();
        if let Some(existing) = weak.upgrade() {
            return Ok(existing);
        }
        let port = socket(address)?;
        let result = Arc::new(Self::new(port));
        *weak = Arc::downgrade(&result);
        Ok(result)
    }

    pub fn existing() -> Option<Arc<Self>> {
        SHARED.lock().unwrap().upgrade()
    }

    fn store(inbox: &mut Inbox, from: SocketAddr, msg: &[u8]) {
        let IpAddr::V4(ip) = from.ip() else { return };
        if msg.len() == 16 && msg.starts_with(MAGIC) {
            if inbox.adverts.len() >= 64 {
                inbox.adverts.pop_front();
            }
            inbox
                .adverts
                .push_back((ip, msg.try_into().unwrap(), Instant::now()));
        } else if (msg == responder::QUERY
            || msg.len() == PACKET_LEN
            || heartbeat::is_question(from, msg))
            && inbox.questions.len() < 32
        {
            inbox
                .questions
                .push_back((from, msg.to_vec(), Instant::now()));
        }
    }

    pub fn forward_advert(&self, from: SocketAddr, msg: &[u8]) {
        if msg.len() == 16 && msg.starts_with(MAGIC) {
            Self::store(&mut self.inbox.lock().unwrap(), from, msg);
        }
    }

    fn poll(&self, inbox: &mut Inbox) {
        let mut bytes = [0; PACKET_LEN + 1];
        for _ in 0..64 {
            match self.udp.recv_from(&mut bytes) {
                Ok((n, from)) => Self::store(inbox, from, &bytes[..n]),
                Err(e)
                    if matches!(
                        e.kind(),
                        io::ErrorKind::Interrupted
                            | io::ErrorKind::ConnectionReset
                            | io::ErrorKind::ConnectionRefused
                    ) =>
                {
                    continue
                }
                Err(_) => break,
            }
        }
    }

    pub fn adverts(&self) -> VecDeque<Advert> {
        let mut inbox = self.inbox.lock().unwrap();
        self.poll(&mut inbox);
        std::mem::take(&mut inbox.adverts)
    }

    pub fn questions(&self) -> VecDeque<Question> {
        let mut inbox = self.inbox.lock().unwrap();
        self.poll(&mut inbox);
        std::mem::take(&mut inbox.questions)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn directed_question_survives_a_picker_tick_but_replies_are_never_questions() {
        let from = SocketAddr::from(([100, 64, 2, 13], 52001));
        let mut inbox = Inbox::default();
        let mut data = [0; 32];
        data[..8].copy_from_slice(b"LUMA4HB?");
        data[8..24].fill(9);
        Shared::store(&mut inbox, from, &data);
        data[7] = b'!';
        Shared::store(&mut inbox, from, &data);
        data[7] = b'?';
        Shared::store(&mut inbox, from, &data[..31]);
        assert_eq!(inbox.questions.len(), 1);
        assert_eq!(inbox.questions[0].1, data);
        assert!(inbox.adverts.is_empty());
    }
}
