//! Carry one endpoint's UDP datagrams over an already authenticated stream.
//! Losing the stream is packet loss, not a fatal socket error: the QUIC driver
//! may already be using another path and must keep polling it.
use crate::net::{Reader, Writer};
use quinn::{
    udp::{RecvMeta, Transmit},
    AsyncUdpSocket, UdpPoller,
};
use std::{
    fmt,
    future::Future,
    io::{self, IoSliceMut},
    net::SocketAddr,
    pin::Pin,
    sync::{atomic::AtomicBool, Arc, Mutex, Weak},
    task::{ready, Context, Poll},
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    sync::{futures::OwnedNotified, mpsc, Notify},
    task::JoinHandle,
};

const MAX: usize = 1500;
// At most 32 queued datagrams plus one in flight per direction (<100 KiB
// of framed data in total), independent of TCP window or peer behaviour.
const QUEUE: usize = 32;

pub(crate) fn attach(
    local: SocketAddr,
    remote: SocketAddr,
    rx: Reader,
    tx: Writer,
) -> Arc<dyn AsyncUdpSocket> {
    start(local, remote, rx, tx, None)
}

pub(crate) fn attach_notified(
    local: SocketAddr,
    remote: SocketAddr,
    rx: Reader,
    tx: Writer,
    eof: Arc<Notify>,
) -> Arc<dyn AsyncUdpSocket> {
    start(local, remote, rx, tx, Some(eof))
}

fn start(
    local: SocketAddr,
    remote: SocketAddr,
    rx: Reader,
    tx: Writer,
    standby: Option<Arc<Notify>>,
) -> Arc<dyn AsyncUdpSocket> {
    let (send, outgoing) = mpsc::channel(QUEUE);
    let (incoming, receive) = mpsc::channel(QUEUE);
    let writable = Arc::new(Notify::new());
    let wake = writable.clone();
    let worker = tokio::spawn(async move {
        let heard = AtomicBool::new(false);
        // Drop both halves and close the queues before waking the path manager.
        let result = tokio::select! {
            r = read_frames(rx, incoming, &heard) => r,
            r = write_frames(tx, outgoing, &wake) => r,
            _ = silent(&heard), if standby.is_some() => Err(io::ErrorKind::TimedOut.into()),
        };
        wake.notify_waiters();
        if result.is_err() {
            if let Some(eof) = standby {
                eof.notify_one();
            }
        }
    });
    Arc::new(Carrier {
        local,
        remote,
        send,
        writable,
        receive: Mutex::new(receive),
        worker,
    })
}

// A forgotten NAT mapping does not always produce a FIN or a socket error.
// A warm standby already gets authenticated traffic several times a second.
// Sample the existing worker without adding packets or one timer per frame.
// The primary TCP transport has its own session-level liveness checks.
async fn silent(heard: &AtomicBool) {
    loop {
        tokio::time::sleep(std::time::Duration::from_secs(3)).await;
        if !heard.swap(false, std::sync::atomic::Ordering::Relaxed) {
            return;
        }
    }
}

async fn read_frames(
    mut rx: Reader,
    incoming: mpsc::Sender<Vec<u8>>,
    heard: &AtomicBool,
) -> io::Result<()> {
    loop {
        let len = rx.read_u16().await? as usize;
        if !(1..=MAX).contains(&len) {
            return Err(io::ErrorKind::InvalidData.into());
        }
        let mut packet = vec![0; len];
        rx.read_exact(&mut packet).await?;
        heard.store(true, std::sync::atomic::Ordering::Relaxed);
        if incoming.send(packet).await.is_err() {
            return Ok(());
        }
    }
}

async fn write_frames(
    mut tx: Writer,
    mut outgoing: mpsc::Receiver<Vec<u8>>,
    wake: &Notify,
) -> io::Result<()> {
    while let Some(frame) = outgoing.recv().await {
        wake.notify_waiters();
        tx.write_all(&frame).await?;
        tx.flush().await?;
    }
    Ok(())
}

struct Carrier {
    local: SocketAddr,
    remote: SocketAddr,
    send: mpsc::Sender<Vec<u8>>,
    writable: Arc<Notify>,
    receive: Mutex<mpsc::Receiver<Vec<u8>>>,
    worker: JoinHandle<()>,
}

impl Drop for Carrier {
    fn drop(&mut self) {
        // The worker owns only the stream and queue halves. Even a stuck
        // read/write cannot keep the socket alive after its last owner exits.
        self.worker.abort();
        self.writable.notify_waiters();
    }
}

impl fmt::Debug for Carrier {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Carrier").finish_non_exhaustive()
    }
}

struct Writable {
    socket: Weak<Carrier>,
    wait: Option<Pin<Box<OwnedNotified>>>,
}

impl fmt::Debug for Writable {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Writable").finish_non_exhaustive()
    }
}

impl UdpPoller for Writable {
    fn poll_writable(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        let Some(io) = self.socket.upgrade() else {
            return Poll::Ready(Ok(()));
        };
        loop {
            if io.send.capacity() > 0 || io.send.is_closed() {
                self.wait = None;
                return Poll::Ready(Ok(()));
            }
            if let Some(wait) = &mut self.wait {
                ready!(wait.as_mut().poll(cx));
                self.wait = None;
            } else {
                // Subscribe before rechecking capacity. Do not hold a queue
                // permit while Quinn is polling a different path.
                self.wait = Some(Box::pin(io.writable.clone().notified_owned()));
            }
        }
    }
}

impl AsyncUdpSocket for Carrier {
    fn create_io_poller(self: Arc<Self>) -> Pin<Box<dyn UdpPoller>> {
        Box::pin(Writable {
            socket: Arc::downgrade(&self),
            wait: None,
        })
    }

    fn local_addr(&self) -> io::Result<SocketAddr> {
        Ok(self.local)
    }

    // Quinn's defaults disable both segmentation and receive coalescing.
    fn try_send(&self, t: &Transmit<'_>) -> io::Result<()> {
        let len = t.contents.len();
        if t.destination != self.remote
            || !(1..=MAX).contains(&len)
            || t.segment_size.is_some_and(|n| n < len)
        {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        let permit = match self.send.try_reserve() {
            Ok(permit) => permit,
            Err(mpsc::error::TrySendError::Full(())) => {
                return Err(io::ErrorKind::WouldBlock.into())
            }
            Err(mpsc::error::TrySendError::Closed(())) => return Ok(()),
        };
        let mut frame = Vec::with_capacity(len + 2);
        frame.extend_from_slice(&(len as u16).to_be_bytes());
        frame.extend_from_slice(t.contents);
        permit.send(frame);
        Ok(())
    }

    fn poll_recv(
        &self,
        cx: &mut Context<'_>,
        bufs: &mut [IoSliceMut<'_>],
        meta: &mut [RecvMeta],
    ) -> Poll<io::Result<usize>> {
        let limit = bufs.len().min(meta.len());
        if limit == 0 {
            return Poll::Ready(Err(io::ErrorKind::InvalidInput.into()));
        }
        let mut receive = self.receive.lock().unwrap();
        let mut count = 0;
        for _ in 0..QUEUE {
            let Poll::Ready(Some(packet)) = receive.poll_recv(cx) else {
                // A permanent EOF leaves this path dormant after draining.
                return if count > 0 {
                    Poll::Ready(Ok(count))
                } else {
                    Poll::Pending
                };
            };
            let len = packet.len();
            if len > bufs[count].len() {
                continue; // Drop oversized datagrams whole, never truncate QUIC.
            }
            bufs[count][..len].copy_from_slice(&packet);
            meta[count] = RecvMeta {
                addr: self.remote,
                len,
                stride: len,
                ecn: None,
                dst_ip: Some(self.local.ip()),
            };
            count += 1;
            if count == limit {
                break;
            }
        }
        if count == 0 {
            // Yield after a full batch of datagrams that did not fit.
            cx.waker().wake_by_ref();
            return Poll::Pending;
        }
        Poll::Ready(Ok(count))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        future::poll_fn,
        net::{Ipv4Addr, SocketAddrV4},
        sync::atomic::{AtomicUsize, Ordering::Relaxed},
        task::{Wake, Waker},
        time::Duration,
    };
    use tokio::{
        io::{duplex, split, DuplexStream},
        time::timeout,
    };

    const A: SocketAddr = SocketAddr::V4(SocketAddrV4::new(Ipv4Addr::LOCALHOST, 41001));
    const B: SocketAddr = SocketAddr::V4(SocketAddrV4::new(Ipv4Addr::LOCALHOST, 41002));
    const DEADLINE: Duration = Duration::from_secs(3);

    fn fixture(capacity: usize) -> (Arc<dyn AsyncUdpSocket>, DuplexStream, Arc<Notify>) {
        let (stream, peer) = duplex(capacity);
        let (rx, tx) = split(stream);
        let eof = Arc::new(Notify::new());
        let io = attach_notified(A, B, Box::new(rx), Box::new(tx), eof.clone());
        (io, peer, eof)
    }

    fn packet(destination: SocketAddr, contents: &[u8]) -> Transmit<'_> {
        Transmit {
            destination,
            contents,
            ecn: None,
            src_ip: None,
            segment_size: None,
        }
    }

    async fn expect(io: &dyn AsyncUdpSocket, from: SocketAddr, bytes: &[u8]) {
        let mut data = [0; MAX];
        let mut meta = [RecvMeta::default()];
        let read = poll_fn(|cx| io.poll_recv(cx, &mut [IoSliceMut::new(&mut data)], &mut meta));
        assert_eq!(timeout(DEADLINE, read).await.unwrap().unwrap(), 1);
        assert_eq!(meta[0].addr, from);
        assert_eq!(meta[0].dst_ip, Some(io.local_addr().unwrap().ip()));
        assert_eq!(meta[0].stride, bytes.len());
        assert_eq!(&data[..meta[0].len], bytes);
    }

    #[tokio::test]
    async fn fragmented_stream_preserves_both_directions_and_probe_boundaries() {
        let (a, peer, _) = fixture(7);
        let (rx, tx) = split(peer);
        let b = attach(B, A, Box::new(rx), Box::new(tx));
        assert_eq!(a.local_addr().unwrap(), A);
        assert_eq!(b.local_addr().unwrap(), B);
        assert_eq!(a.max_transmit_segments(), 1);
        assert_eq!(a.max_receive_segments(), 1);
        for n in [64, 1200, MAX] {
            a.try_send(&packet(B, &vec![1; n])).unwrap();
            b.try_send(&packet(A, &vec![2; n])).unwrap();
        }
        for n in [64, 1200, MAX] {
            expect(b.as_ref(), A, &vec![1; n]).await;
            expect(a.as_ref(), B, &vec![2; n]).await;
        }
        for t in [
            packet(B, &[]),
            packet(B, &[0; MAX + 1]),
            packet(A, &[0; 64]),
            Transmit {
                segment_size: Some(64),
                ..packet(B, &[0; 128])
            },
        ] {
            assert_eq!(
                a.try_send(&t).unwrap_err().kind(),
                io::ErrorKind::InvalidInput
            );
        }
    }

    #[derive(Default)]
    struct Counter(AtomicUsize);
    impl Wake for Counter {
        fn wake(self: Arc<Self>) {
            self.0.fetch_add(1, Relaxed);
        }
    }

    #[tokio::test]
    async fn blocked_writers_sleep_then_all_wake_on_capacity_or_eof() {
        let (io, mut peer, eof) = fixture(1);
        let t = packet(B, &[9; 64]);
        for _ in 0..QUEUE {
            io.try_send(&t).unwrap();
        }
        let mut first = io.clone().create_io_poller();
        let mut second = io.clone().create_io_poller();
        let count = Arc::new(Counter::default());
        let waker = Waker::from(count.clone());
        let mut cx = Context::from_waker(&waker);
        for expected in [0, 2] {
            assert_eq!(
                io.try_send(&t).unwrap_err().kind(),
                io::ErrorKind::WouldBlock
            );
            assert!(first.as_mut().poll_writable(&mut cx).is_pending());
            assert!(second.as_mut().poll_writable(&mut cx).is_pending());
            assert_eq!(count.0.load(Relaxed), expected);
            if expected == 0 {
                // The worker dequeues exactly one frame, then stalls writing.
                assert_eq!(
                    timeout(DEADLINE, peer.read_u16()).await.unwrap().unwrap(),
                    64
                );
            } else {
                tokio::task::yield_now().await;
                assert_eq!(count.0.load(Relaxed), expected);
                peer.shutdown().await.unwrap();
                timeout(DEADLINE, eof.notified()).await.unwrap();
            }
            assert_eq!(count.0.load(Relaxed), expected + 2);
            assert!(first.as_mut().poll_writable(&mut cx).is_ready());
            assert!(second.as_mut().poll_writable(&mut cx).is_ready());
            io.try_send(&t).unwrap();
        }
    }

    #[tokio::test]
    async fn bad_length_or_truncated_packet_drains_only_complete_frames() {
        for bad in [&[0, 0][..], &[5, 221], &[0, 2, 1], &[1]] {
            let (io, mut peer, eof) = fixture(64);
            peer.write_all(&[0, 2, 7, 8]).await.unwrap();
            peer.write_all(bad).await.unwrap();
            if bad.len() != 2 {
                peer.shutdown().await.unwrap();
            }
            timeout(DEADLINE, eof.notified()).await.unwrap();
            expect(io.as_ref(), B, &[7, 8]).await;
            let mut cx = Context::from_waker(Waker::noop());
            assert!(io
                .poll_recv(
                    &mut cx,
                    &mut [IoSliceMut::new(&mut [0; MAX])],
                    &mut [RecvMeta::default()],
                )
                .is_pending());
            assert!(std::pin::pin!(eof.notified()).poll(&mut cx).is_pending());
            io.try_send(&packet(B, &[0; 64])).unwrap();
        }
    }

    #[tokio::test]
    async fn broken_writer_notifies_even_with_a_pending_reader() {
        let (rx, _peer) = duplex(1);
        let (tx, broken) = duplex(1);
        drop(broken);
        let eof = Arc::new(Notify::new());
        let io = attach_notified(A, B, Box::new(rx), Box::new(tx), eof.clone());
        io.try_send(&packet(B, &[2; 64])).unwrap();
        timeout(DEADLINE, eof.notified()).await.unwrap();
    }

    #[tokio::test]
    async fn full_receive_queue_bounds_reads_but_still_allows_transmission() {
        let (io, mut peer, _) = fixture(3);
        // One frame in the worker, one in the three-byte duplex buffer.
        let frame = [0, 1, 42];
        timeout(DEADLINE, peer.write_all(&frame.repeat(QUEUE + 2)))
            .await
            .unwrap()
            .unwrap();
        assert!(std::pin::pin!(peer.write(&frame))
            .poll(&mut Context::from_waker(Waker::noop()))
            .is_pending());
        io.try_send(&packet(B, &[5])).unwrap();
        let mut reply = [0; 3];
        timeout(DEADLINE, peer.read_exact(&mut reply))
            .await
            .unwrap()
            .unwrap();
        assert_eq!(reply, [0, 1, 5]);
        expect(io.as_ref(), B, &[42]).await;
        timeout(DEADLINE, peer.write_all(&frame))
            .await
            .unwrap()
            .unwrap();
    }

    #[tokio::test]
    async fn last_drop_releases_blocked_stream_even_with_a_retained_poller() {
        let (io, mut peer, _) = fixture(1);
        let _poller = io.clone().create_io_poller();
        io.try_send(&packet(B, &[3; MAX])).unwrap();
        assert_eq!(timeout(DEADLINE, peer.read_u8()).await.unwrap().unwrap(), 5);
        drop(io);
        timeout(DEADLINE, peer.read_to_end(&mut Vec::new()))
            .await
            .unwrap()
            .unwrap();
    }
}
