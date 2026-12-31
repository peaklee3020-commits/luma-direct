//! Preserve QUIC when an adapter rejects one of the advanced Winsock options.
//! Quinn's native socket remains the fast path. The fallback uses ordinary UDP
//! sendto/recvfrom without ECN or segmentation offload. Authentication,
//! congestion control and application negotiation are identical on both paths.
use quinn::{
    udp::{RecvMeta, Transmit},
    AsyncUdpSocket, Runtime, ServerConfig, TokioRuntime, UdpPoller,
};
use std::{
    io::{self, IoSliceMut},
    net::SocketAddr,
    pin::Pin,
    sync::Arc,
    task::{ready, Context, Poll},
};
use tokio::{io::ReadBuf, net::UdpSocket};

#[derive(Clone)]
pub(crate) struct Endpoint {
    inner: quinn::Endpoint,
    pub paths: Option<Arc<crate::paths::Socket>>,
}
impl std::ops::Deref for Endpoint {
    type Target = quinn::Endpoint;
    fn deref(&self) -> &Self::Target {
        &self.inner
    }
}
impl std::ops::DerefMut for Endpoint {
    fn deref_mut(&mut self) -> &mut Self::Target {
        &mut self.inner
    }
}
pub(crate) fn wrap(sock: std::net::UdpSocket) -> io::Result<Arc<dyn AsyncUdpSocket>> {
    Ok(match TokioRuntime.wrap_udp_socket(sock.try_clone()?) {
        Ok(fast) => fast,
        Err(_) => Arc::new(Portable(UdpSocket::from_std(sock)?)),
    })
}
pub(crate) async fn path(sock: std::net::UdpSocket) -> io::Result<Arc<dyn AsyncUdpSocket>> {
    let io = wrap(sock)?;
    let mut ready = io.clone().create_io_poller();
    tokio::time::timeout(
        std::time::Duration::from_millis(300),
        std::future::poll_fn(|cx| ready.as_mut().poll_writable(cx)),
    )
    .await??;
    Ok(io)
}

pub fn endpoint(
    sock: std::net::UdpSocket,
    config: Option<ServerConfig>,
    routed: bool,
) -> io::Result<Endpoint> {
    abstract_endpoint(wrap(sock)?, config, routed, false)
}
pub(crate) fn abstract_endpoint(
    socket: Arc<dyn AsyncUdpSocket>,
    config: Option<ServerConfig>,
    routed: bool,
    tcp_origin: bool,
) -> io::Result<Endpoint> {
    let rt = Arc::new(TokioRuntime);
    let paths = routed.then(|| crate::paths::Socket::new(socket.clone(), tcp_origin));
    let io = paths
        .clone()
        .map_or(socket, |s| s as Arc<dyn AsyncUdpSocket>);
    let inner = quinn::Endpoint::new_with_abstract_socket(Default::default(), config, io, rt)?;
    Ok(Endpoint { inner, paths })
}

#[derive(Debug)]
struct Portable(UdpSocket);
#[derive(Debug)]
struct Writable(Arc<Portable>);
impl UdpPoller for Writable {
    fn poll_writable(self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        self.0 .0.poll_send_ready(cx)
    }
}
impl AsyncUdpSocket for Portable {
    fn create_io_poller(self: Arc<Self>) -> Pin<Box<dyn UdpPoller>> {
        Box::pin(Writable(self))
    }
    fn try_send(&self, t: &Transmit) -> io::Result<()> {
        self.0.try_send_to(t.contents, t.destination).map(|_| ())
    }
    fn poll_recv(
        &self,
        cx: &mut Context<'_>,
        bufs: &mut [IoSliceMut<'_>],
        meta: &mut [RecvMeta],
    ) -> Poll<io::Result<usize>> {
        let mut dst = ReadBuf::new(&mut bufs[0]);
        loop {
            let addr = match ready!(self.0.poll_recv_from(cx, &mut dst)) {
                Ok(addr) => addr,
                Err(e) if e.kind() == io::ErrorKind::ConnectionReset => continue,
                Err(e) => return Poll::Ready(Err(e)),
            };
            let len = dst.filled().len();
            if len == 0 {
                continue;
            }
            meta[0] = RecvMeta {
                addr,
                len,
                stride: len,
                ecn: None,
                dst_ip: None,
            };
            return Poll::Ready(Ok(1));
        }
    }
    fn local_addr(&self) -> io::Result<SocketAddr> {
        self.0.local_addr()
    }
}
