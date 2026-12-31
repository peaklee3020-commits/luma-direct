//! A single QUIC connection keeps its original address pair, stream offsets,
//! keys and packet numbers. Only its already encrypted datagrams may use a
//! different, independently checked socket. No new QUIC listener is created.
use super::{
    probe::{Proof, LARGE},
    Table,
};
use quinn::{
    udp::{RecvMeta, Transmit},
    AsyncUdpSocket, UdpPoller,
};
use std::{
    fmt,
    io::{self, IoSliceMut},
    net::SocketAddr,
    pin::Pin,
    sync::{
        atomic::{AtomicUsize, Ordering::Relaxed},
        Arc, Mutex,
    },
    task::{Context, Poll, Waker},
};

#[derive(Default)]
struct Binding {
    table: Option<Arc<Table>>,
    driver: Option<Waker>,
    writers: Vec<Waker>,
}

pub(crate) struct Socket {
    pub(crate) tcp_origin: bool,
    pub(super) origin: Arc<dyn AsyncUdpSocket>,
    state: Mutex<Binding>,
    cursor: AtomicUsize,
}

impl fmt::Debug for Socket {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("SessionSocket").finish_non_exhaustive()
    }
}
impl Socket {
    pub(crate) fn new(origin: Arc<dyn AsyncUdpSocket>, tcp_origin: bool) -> Arc<Self> {
        Arc::new(Self {
            origin,
            tcp_origin,
            state: Mutex::default(),
            cursor: 0.into(),
        })
    }
    pub(super) fn install(&self, table: Option<Arc<Table>>) {
        let driver = {
            let mut slot = self.state.lock().unwrap();
            slot.table = table;
            slot.driver.take()
        };
        if let Some(w) = driver {
            w.wake();
        }
        self.changed();
    }
    pub(super) fn changed(&self) {
        let writers = std::mem::take(&mut self.state.lock().unwrap().writers);
        for w in writers {
            w.wake();
        }
    }
    fn sending(&self, writer: Option<&Waker>) -> Arc<dyn AsyncUdpSocket> {
        let mut state = self.state.lock().unwrap();
        if let Some(w) = writer {
            if !state.writers.iter().any(|other| other.will_wake(w)) {
                state.writers.push(w.clone());
            }
        }
        if let Some(table) = &state.table {
            let p = &table.paths[table.active.load(Relaxed)];
            if p.local != 0 && p.live.load(Relaxed) {
                return table.ports[p.local].clone();
            }
        }
        self.origin.clone()
    }
    fn current(&self, cx: Option<&Context<'_>>) -> Option<Arc<Table>> {
        let mut slot = self.state.lock().unwrap();
        if let Some(cx) = cx {
            if slot
                .driver
                .as_ref()
                .is_none_or(|w| !w.will_wake(cx.waker()))
            {
                slot.driver = Some(cx.waker().clone());
            }
        }
        slot.table.clone()
    }
}

pub(super) fn raw(
    io: &dyn AsyncUdpSocket,
    dest: SocketAddr,
    src: Option<std::net::IpAddr>,
    packet: &[u8],
) -> io::Result<()> {
    io.try_send(&Transmit {
        destination: dest,
        ecn: None,
        contents: packet,
        segment_size: None,
        src_ip: src,
    })
}

// A full TCP queue must not keep the new UDP interface asleep. Each QUIC
// driver polls the currently selected link, not a socket fixed at startup.
#[derive(Debug)]
struct Writable {
    socket: Arc<Socket>,
    io: std::sync::Weak<dyn AsyncUdpSocket>,
    poller: Pin<Box<dyn UdpPoller>>,
}
impl UdpPoller for Writable {
    fn poll_writable(self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        let this = self.get_mut();
        let io = this.socket.sending(None);
        if !std::sync::Weak::ptr_eq(&this.io, &Arc::downgrade(&io)) {
            this.io = Arc::downgrade(&io);
            this.poller = io.clone().create_io_poller();
        }
        let poll = this.poller.as_mut().poll_writable(cx);
        if poll.is_pending() && !Arc::ptr_eq(&io, &this.socket.sending(Some(cx.waker()))) {
            cx.waker().wake_by_ref();
        }
        poll
    }
}
impl AsyncUdpSocket for Socket {
    fn create_io_poller(self: Arc<Self>) -> Pin<Box<dyn UdpPoller>> {
        Box::pin(Writable {
            io: Arc::downgrade(&self.origin),
            poller: self.origin.clone().create_io_poller(),
            socket: self,
        })
    }
    fn local_addr(&self) -> io::Result<SocketAddr> {
        self.origin.local_addr()
    }
    fn max_transmit_segments(&self) -> usize {
        // A single datagram is the atomic unit on all possible carriers.
        1
    }
    fn max_receive_segments(&self) -> usize {
        self.origin.max_receive_segments()
    }
    // MTU discovery on the entry network cannot determine another NIC's MTU.
    fn may_fragment(&self) -> bool {
        true
    }
    fn try_send(&self, t: &Transmit<'_>) -> io::Result<()> {
        if let Some(tabs) = self.current(None) {
            let path = &tabs.paths[tabs.active.load(Relaxed)];
            if path.local != 0 && t.destination == tabs.paths[0].peer && path.live.load(Relaxed) {
                let io = &tabs.ports[path.local];
                let alt = Transmit {
                    destination: path.peer,
                    src_ip: None,
                    ..*t
                };
                match io.try_send(&alt) {
                    Ok(()) => return Ok(()),
                    Err(e) if e.kind() == io::ErrorKind::WouldBlock => return Err(e),
                    Err(_) => {}
                }
                // Keep the original path usable while a failed NIC ages out.
            }
            if tabs.blocked.load(Relaxed) && t.destination == tabs.paths[0].peer {
                // No direct path yet, or it just failed. QUIC will retransmit
                // when a fresh path wins. Do not leak data onto a relay.
                return Ok(());
            }
        }
        self.origin.try_send(t)
    }
    fn poll_recv(
        &self,
        cx: &mut Context<'_>,
        bufs: &mut [IoSliceMut<'_>],
        meta: &mut [RecvMeta],
    ) -> Poll<io::Result<usize>> {
        let Some(tabs) = self.current(Some(cx)) else {
            return self.origin.poll_recv(cx, bufs, meta);
        };
        let primary = &tabs.paths[0];
        let count = tabs.ports.len();
        let start = self.cursor.fetch_add(1, Relaxed) % count;
        for n in 0..count {
            let local = (start + n) % count;
            let io = &tabs.ports[local];
            let received = match io.poll_recv(cx, bufs, meta) {
                Poll::Pending => continue,
                Poll::Ready(Ok(k)) => k,
                Poll::Ready(Err(e)) if local == 0 && tabs.active.load(Relaxed) == 0 => {
                    return Poll::Ready(Err(e))
                }
                Poll::Ready(Err(_)) => continue,
            };
            for (m, chunk) in meta.iter_mut().zip(bufs.iter()).take(received) {
                if local == 0 && m.addr != primary.peer {
                    continue;
                }
                let Some((index, path)) = tabs
                    .paths
                    .iter()
                    .enumerate()
                    .find(|(_, p)| p.local == local && p.peer == m.addr)
                else {
                    m.len = 0;
                    continue;
                };
                let packet = &chunk[..m.len];
                if Proof::reserved(packet) {
                    let mut response = [0; LARGE];
                    let mut h = path.samples.lock().unwrap();
                    if let Some(reply) = h.incoming(
                        &tabs.proof,
                        path.pair,
                        packet,
                        std::time::Instant::now(),
                        tabs.active.load(Relaxed) == index,
                        &mut response,
                    ) {
                        let _ = raw(io.as_ref(), m.addr, m.dst_ip, reply);
                    }
                    // Consumed by the path manager, never by QUIC.
                    m.len = 0;
                } else if local == 0 && tabs.blocked.load(Relaxed) {
                    m.len = 0;
                } else if local != 0 {
                    if path.live.load(Relaxed) {
                        m.addr = primary.peer;
                        m.dst_ip = tabs.origin_ip;
                    } else {
                        m.len = 0;
                    }
                }
            }
            return Poll::Ready(Ok(received));
        }
        Poll::Pending
    }
}
