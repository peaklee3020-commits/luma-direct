//! The explicit IP is the rendezvous address. Only after authentication
//! can a routed session probe additional peer addresses in paths.rs.
use crate::{auth, udp::Endpoint};
use anyhow::{anyhow, ensure, Context, Result};
use quinn::crypto::rustls::{QuicClientConfig, QuicServerConfig};
use socket2::{Domain, Protocol, Socket, Type};
use std::{
    io,
    net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, UdpSocket},
    sync::Arc,
    time::Duration,
};
use tokio::{
    io::{AsyncRead, AsyncWrite},
    net::{TcpListener, TcpSocket, TcpStream},
    sync::{RwLock, RwLockReadGuard},
    time::{sleep, timeout},
};
use tokio_rustls::{TlsAcceptor, TlsConnector, TlsStream};

pub const PORT: u16 = 49327;
pub type Reader = Box<dyn AsyncRead + Unpin + Send>;
pub type Writer = Box<dyn AsyncWrite + Unpin + Send>;
#[derive(Copy, Clone, PartialEq, Eq)]
pub enum Mode {
    Fixed,
    UdpOnly,
    Auto,
}
pub struct Wire {
    pub tx: Writer,
    pub rx: Reader,
    pub binding: [u8; 32],
    pub peer: SocketAddr,
    pub session_secret: Option<zeroize::Zeroizing<[u8; 32]>>,
    pub displays: bool,
    pub compact: bool,
    pub indexed: bool,
    pub retrying: bool,
    pub quic: Option<quinn::Connection>,
    pub paths: Option<Arc<crate::paths::Socket>>,
    pub standby: Option<Arc<TcpListener>>,
    _endpoint: Option<Endpoint>,
}
impl Drop for Wire {
    fn drop(&mut self) {
        if let Some(q) = &self.quic {
            if self.retrying {
                q.close(4u32.into(), b"interrupted");
            } else {
                q.close(0u32.into(), b"closed");
            }
        }
    }
}
impl Wire {
    pub(super) fn recovery_socket(&self) -> Option<Endpoint> {
        self._endpoint
            .clone()
            .filter(|ep| !ep.paths.as_ref().is_some_and(|s| s.tcp_origin))
    }
    pub(super) async fn reopen(ep: Endpoint, target: SocketAddr) -> Result<Self> {
        let connection = ep.connect(target, auth::NAME)?.await?;
        Self::quic(connection, ep, false).await
    }
    pub fn stop_listening(&mut self) {
        if let Some(ep) = self._endpoint.as_mut() {
            ep.set_server_config(None);
        }
    }
    async fn quic(conn: quinn::Connection, endpoint: Endpoint, host: bool) -> Result<Self> {
        let mut binding = [0; 32];
        conn.export_keying_material(&mut binding, auth::LABEL, &[])
            .map_err(|_| anyhow!("QUIC 认证失败"))?;
        let handshake = conn
            .handshake_data()
            .and_then(|data| data.downcast::<quinn::crypto::rustls::HandshakeData>().ok());
        let protocol = handshake.as_ref().and_then(|d| d.protocol.as_deref());
        let routed = protocol == Some(auth::ROUTED);
        let indexed = routed || protocol == Some(auth::CURRENT);
        let compact = indexed || protocol == Some(auth::V6);
        let displays = compact || protocol == Some(auth::V5);
        let modern = displays || protocol == Some(auth::V4);
        let session_secret = if modern {
            let mut key = zeroize::Zeroizing::new([0u8; 32]);
            conn.export_keying_material(key.as_mut(), auth::SESSION, &[])
                .map_err(|_| anyhow!("无法建立会话"))?;
            Some(key)
        } else {
            None
        };
        let (tx, rx) = if host {
            conn.accept_bi().await?
        } else {
            conn.open_bi().await?
        };
        Ok(Self {
            tx: Box::new(tx),
            rx: Box::new(rx),
            binding,
            peer: canonical(conn.remote_address()),
            session_secret,
            displays,
            compact,
            indexed,
            retrying: false,
            quic: Some(conn),
            paths: endpoint.paths.clone().filter(|_| routed),
            standby: None,
            _endpoint: Some(endpoint),
        })
    }
    #[cfg(test)]
    async fn tcp(sock: TcpStream, server: Option<Arc<rustls::ServerConfig>>) -> Result<Self> {
        Self::tls(sock, server, false).await
    }
    async fn tls(
        sock: TcpStream,
        server: Option<Arc<rustls::ServerConfig>>,
        auto: bool,
    ) -> Result<Self> {
        let local = canonical(sock.local_addr()?);
        let peer = canonical(sock.peer_addr()?);
        sock.set_nodelay(true)?;
        let tls: TlsStream<_> = if let Some(c) = server {
            TlsAcceptor::from(c).accept(sock).await?.into()
        } else {
            let mut config = auth::client();
            if auto {
                config.alpn_protocols.insert(0, auth::CARRIER.to_vec());
            }
            TlsConnector::from(Arc::new(config))
                .connect(auth::NAME.try_into()?, sock)
                .await?
                .into()
        };
        let binding = match &tls {
            TlsStream::Client(s) => {
                s.get_ref()
                    .1
                    .export_keying_material([0; 32], auth::LABEL, Some(&[]))?
            }
            TlsStream::Server(s) => {
                s.get_ref()
                    .1
                    .export_keying_material([0; 32], auth::LABEL, Some(&[]))?
            }
        };
        let protocol = match &tls {
            TlsStream::Client(s) => s.get_ref().1.alpn_protocol(),
            TlsStream::Server(s) => s.get_ref().1.alpn_protocol(),
        };
        if auto && protocol == Some(auth::CARRIER) {
            // Keep a single authenticated QUIC session even when the
            // rendezvous required TCP. Later datagrams can move to UDP.
            let host = matches!(tls, TlsStream::Server(_));
            let (rx, tx) = tokio::io::split(tls);
            let io = crate::paths::carrier::attach(local, peer, Box::new(rx), Box::new(tx));
            let server = if host {
                Some(quic_server(Arc::new(auth::server()?), true)?)
            } else {
                None
            };
            let mut ep = crate::udp::abstract_endpoint(io, server, true, true)?;
            let q = if host {
                ep.accept().await.context("TCP 备用通道已关闭")?.await?
            } else {
                ep.set_default_client_config(quic_client(true)?);
                ep.connect(peer, auth::NAME)?.await?
            };
            return Self::quic(q, ep, host).await;
        }
        let indexed = protocol == Some(auth::CURRENT);
        let compact = indexed || protocol == Some(auth::V6);
        let displays = compact || protocol == Some(auth::V5);
        let modern = displays || protocol == Some(auth::V4);
        let session_secret = match &tls {
            TlsStream::Client(s) if modern => Some(zeroize::Zeroizing::new(
                s.get_ref()
                    .1
                    .export_keying_material([0; 32], auth::SESSION, Some(&[]))?,
            )),
            TlsStream::Server(s) if modern => Some(zeroize::Zeroizing::new(
                s.get_ref()
                    .1
                    .export_keying_material([0; 32], auth::SESSION, Some(&[]))?,
            )),
            _ => None,
        };
        let (rx, tx) = tokio::io::split(tls);
        Ok(Self {
            tx: Box::new(tx),
            rx: Box::new(rx),
            binding,
            peer,
            session_secret,
            displays,
            compact,
            indexed,
            retrying: false,
            quic: None,
            paths: None,
            standby: None,
            _endpoint: None,
        })
    }
}

pub fn parse(s: &str) -> Result<SocketAddr> {
    let s = s.trim();
    let addr = match s.parse::<IpAddr>() {
        Ok(ip) => SocketAddr::new(ip, PORT),
        Err(_) => s
            .parse::<SocketAddr>()
            .context("请输入对方的 IP 或 IP:端口")?,
    };
    let addr = canonical(addr);
    ensure!(
        addr.port() != 0
            && !addr.ip().is_multicast()
            && !addr.ip().is_unspecified()
            && addr.ip() != IpAddr::V4(Ipv4Addr::BROADCAST),
        "无效的直连地址"
    );
    Ok(addr)
}
fn canonical(mut addr: SocketAddr) -> SocketAddr {
    addr.set_ip(addr.ip().to_canonical());
    addr
}
fn local(v6: bool, port: u16) -> SocketAddr {
    if v6 {
        SocketAddr::new(Ipv6Addr::UNSPECIFIED.into(), port)
    } else {
        SocketAddr::new(Ipv4Addr::UNSPECIFIED.into(), port)
    }
}
// A loopback peer must never open its reverse listener on LAN/VPN interfaces.
// For real peers keep routing and interface selection with the OS.
fn client_bind(target: SocketAddr, port: u16) -> SocketAddr {
    if target.ip().is_loopback() {
        SocketAddr::new(target.ip(), port)
    } else {
        local(target.is_ipv6(), port)
    }
}
fn quic_client(routed: bool) -> Result<quinn::ClientConfig> {
    let mut client = auth::client();
    if routed {
        client.alpn_protocols.insert(0, auth::ROUTED.to_vec());
    }
    let mut config = quinn::ClientConfig::new(Arc::new(QuicClientConfig::try_from(client)?));
    config.transport_config(transport(routed));
    Ok(config)
}
fn quic_server(mut tls: Arc<rustls::ServerConfig>, routed: bool) -> Result<quinn::ServerConfig> {
    if routed {
        Arc::make_mut(&mut tls)
            .alpn_protocols
            .insert(0, auth::ROUTED.to_vec());
    }
    let mut server = quinn::ServerConfig::with_crypto(Arc::new(QuicServerConfig::try_from(tls)?));
    server.transport_config(transport(routed));
    server.migration(false);
    Ok(server)
}
fn transport(routed: bool) -> Arc<quinn::TransportConfig> {
    let mut t = quinn::TransportConfig::default();
    t.max_concurrent_bidi_streams((if routed { 2u32 } else { 1u32 }).into())
        .max_concurrent_uni_streams(1u32.into())
        .keep_alive_interval(Some(Duration::from_secs(2)))
        .max_idle_timeout(Some(Duration::from_secs(10).try_into().unwrap()))
        .stream_receive_window((4u32 * 1024 * 1024).into())
        .send_window(4 * 1024 * 1024)
        .datagram_receive_buffer_size(Some(32 * 1024))
        .datagram_send_buffer_size(8192)
        .initial_rtt(Duration::from_millis(35));
    if routed {
        // A packet size learned on one NIC may exceed the other path's MTU.
        // Validate that both links can actually return a 1200-byte payload.
        t.mtu_discovery_config(None);
    }
    Arc::new(t)
}
pub(crate) fn udp(bind: SocketAddr) -> io::Result<UdpSocket> {
    let s = Socket::new(Domain::for_address(bind), Type::DGRAM, Some(Protocol::UDP))?;
    if bind.is_ipv6() {
        s.set_only_v6(false)?
    }
    let _ = s.set_recv_buffer_size(4 * 1024 * 1024);
    let _ = s.set_send_buffer_size(2 * 1024 * 1024);
    s.set_nonblocking(true)?;
    s.bind(&bind.into())?;
    Ok(s.into())
}
fn tcp(bind: SocketAddr, reuse: bool) -> io::Result<Socket> {
    let s = Socket::new(Domain::for_address(bind), Type::STREAM, Some(Protocol::TCP))?;
    if bind.is_ipv6() {
        s.set_only_v6(false)?
    }
    #[cfg(unix)]
    s.set_reuse_address(true)?;
    if reuse {
        #[cfg(unix)]
        s.set_reuse_port(true)?;
        #[cfg(windows)]
        s.set_reuse_address(true)?;
    }
    s.set_nonblocking(true)?;
    s.bind(&bind.into())?;
    Ok(s)
}
pub(crate) fn listener(bind: SocketAddr, reuse: bool) -> io::Result<TcpListener> {
    let s = tcp(bind, reuse)?;
    s.listen(8)?;
    TcpListener::from_std(s.into())
}
async fn dial(target: SocketAddr, port: u16, ip: Option<IpAddr>) -> io::Result<TcpStream> {
    let addr = ip.map_or_else(|| client_bind(target, port), |ip| SocketAddr::new(ip, port));
    let sock = tcp(addr, true)?;
    TcpSocket::from_std_stream(sock.into())
        .connect(target)
        .await
}
async fn punch_tcp(target: Option<SocketAddr>, port: u16, ip: Option<IpAddr>) -> TcpStream {
    let Some(target) = target else {
        return std::future::pending().await;
    };
    loop {
        if let Ok(Ok(s)) = timeout(Duration::from_millis(1050), dial(target, port, ip)).await {
            return s;
        }
        sleep(Duration::from_millis(350)).await;
    }
}
async fn punch_udp(sock: &Option<UdpSocket>, peer: Option<SocketAddr>) {
    if let (Some(sock), Some(peer)) = (sock, peer) {
        loop {
            // No credentials or identifying information leave the socket.
            let _ = sock.send_to(b"LD1", peer);
            sleep(Duration::from_millis(420)).await;
        }
    }
    std::future::pending().await
}

pub struct Listeners {
    endpoint: Option<Endpoint>,
    tcp: Option<Arc<TcpListener>>,
    config: Arc<rustls::ServerConfig>,
    probe: Option<UdpSocket>,
    target: Option<SocketAddr>,
    port: u16,
    bind_ip: Option<IpAddr>,
    mode: Mode,
}
impl Listeners {
    #[cfg(test)]
    pub fn with_socket(
        port: u16,
        target: Option<SocketAddr>,
        tcp_only: bool,
        socket: Option<Endpoint>,
        bind_ip: Option<IpAddr>,
    ) -> Result<Self> {
        Self::listen(port, target, tcp_only, socket, bind_ip, false)
    }
    #[cfg(test)]
    pub fn listen(
        port: u16,
        target: Option<SocketAddr>,
        tcp_only: bool,
        socket: Option<Endpoint>,
        bind_ip: Option<IpAddr>,
        preferred: bool,
    ) -> Result<Self> {
        Self::open(
            port,
            target,
            tcp_only,
            socket,
            bind_ip,
            if preferred && !tcp_only {
                Mode::UdpOnly
            } else {
                Mode::Fixed
            },
        )
    }
    pub fn open(
        port: u16,
        target: Option<SocketAddr>,
        tcp_only: bool,
        socket: Option<Endpoint>,
        bind_ip: Option<IpAddr>,
        mode: Mode,
    ) -> Result<Self> {
        let mode = if tcp_only { Mode::Fixed } else { mode };
        if let Some(ip) = bind_ip {
            ensure!(
                !ip.is_unspecified() && !ip.is_multicast() && ip != IpAddr::V4(Ipv4Addr::BROADCAST),
                "请选择有效的本机网卡地址"
            );
            ensure!(
                target.is_none_or(|p| p.is_ipv6() == ip.is_ipv6()),
                "共享网卡与打洞地址需要同为 IPv4 或 IPv6"
            );
            if let Some(ep) = socket.as_ref() {
                ensure!(ep.local_addr()?.ip() == ip, "网卡已变更，请等待原网卡恢复");
            }
        }
        let mut config = Arc::new(auth::server()?);
        let bind = match (bind_ip, target) {
            (Some(ip), _) => SocketAddr::new(ip, port),
            (None, Some(a)) if a.ip().is_loopback() => SocketAddr::new(a.ip(), port),
            _ => local(target.is_none_or(|a| a.is_ipv6()), port),
        };
        let open_tcp = |addr| listener(addr, target.is_some());
        let tcp = if mode == Mode::UdpOnly {
            None
        } else {
            open_tcp(bind)
                .or_else(|e| {
                    if target.is_none() && bind_ip.is_none() {
                        open_tcp(local(false, port))
                    } else {
                        Err(e)
                    }
                })
                .ok()
        };
        let mut probe = None;
        let mut endpoint = socket;
        if !tcp_only {
            let routed = mode != Mode::Fixed;
            let server = quic_server(config.clone(), routed)?;
            if let Some(old) = endpoint.as_ref() {
                old.set_server_config(Some(server));
            } else if let Ok(sock) = udp(bind).or_else(|e| {
                if target.is_none() && bind_ip.is_none() {
                    udp(local(false, port))
                } else {
                    Err(e)
                }
            }) {
                if target.is_some() {
                    probe = Some(sock.try_clone()?);
                }
                endpoint = crate::udp::endpoint(sock, Some(server), routed).ok();
            }
        }
        ensure!(
            endpoint.is_some() || tcp.is_some(),
            "端口 {port} 不可用，请检查是否重复开启共享"
        );
        if mode == Mode::Auto {
            Arc::make_mut(&mut config)
                .alpn_protocols
                .insert(0, auth::CARRIER.to_vec());
        }
        Ok(Self {
            endpoint,
            tcp: tcp.map(Arc::new),
            config,
            probe,
            target,
            port,
            bind_ip,
            mode,
        })
    }
    pub fn description(&self) -> String {
        let mode = match (self.endpoint.is_some(), self.tcp.is_some()) {
            (true, true) => "UDP / TCP",
            (true, false) => "UDP",
            _ => "TCP",
        };
        format!(
            "{} · {} · {}",
            mode,
            self.port,
            if self.target.is_some() {
                "双向打洞中"
            } else {
                "等待直连"
            }
        )
    }
    fn allowed(&self, a: SocketAddr) -> bool {
        self.target.is_none_or(|t| t.ip() == canonical(a).ip())
    }
    pub async fn accept(&self) -> Result<Wire> {
        // Recovery listeners belong to an already admitted session.
        let enabled = RwLock::new(true);
        let (wire, _) = self.accept_guarded(&enabled).await?;
        Ok(wire)
    }
    pub async fn accept_guarded<'a>(
        &self,
        enabled: &'a RwLock<bool>,
    ) -> Result<(Wire, RwLockReadGuard<'a, bool>)> {
        let quic = async {
            let Some(ep) = &self.endpoint else {
                return std::future::pending().await;
            };
            loop {
                let inc = ep.accept().await.context("UDP 端口已关闭")?;
                if !self.allowed(inc.remote_address()) {
                    inc.ignore();
                    continue;
                }
                if !inc.remote_address_validated() && inc.may_retry() {
                    let _ = inc.retry();
                    continue;
                }
                let attempt = enabled.read().await;
                if !*attempt {
                    inc.ignore();
                    continue;
                }
                if let Ok(Ok(mut w)) = timeout(Duration::from_secs(4), async {
                    Wire::quic(inc.await?, ep.clone(), true).await
                })
                .await
                {
                    if self.mode == Mode::Auto && w.paths.is_some() {
                        w.standby = self.tcp.clone();
                    }
                    return Ok((w, attempt));
                }
            }
        };
        let tcp = async {
            if self.mode == Mode::UdpOnly {
                return std::future::pending().await;
            }
            loop {
                let inbound = async {
                    let Some(listener) = &self.tcp else {
                        return std::future::pending().await;
                    };
                    listener.accept().await.map(|p| p.0)
                };
                // With an explicit reverse destination the sharer starts
                // first. Let UDP win before it actively dials the reverse
                // TCP port. A TCP-only controller can still connect now.
                let reverse = async {
                    if self.mode == Mode::Auto && self.endpoint.is_some() {
                        sleep(Duration::from_millis(2500)).await;
                    }
                    punch_tcp(self.target, self.port, self.bind_ip).await
                };
                let s = tokio::select! {
                    s=inbound=>s?,
                    s=reverse=>s
                };
                if !self.allowed(s.peer_addr()?) {
                    continue;
                }
                let attempt = enabled.read().await;
                if !*attempt {
                    continue;
                }
                if let Ok(Ok(w)) = timeout(
                    Duration::from_secs(3),
                    Wire::tls(s, Some(self.config.clone()), self.mode == Mode::Auto),
                )
                .await
                {
                    return Ok((w, attempt));
                }
            }
        };
        tokio::select! {
            r=quic=>r,
            r=tcp=>r,
            _=punch_udp(&self.probe,self.target)=>unreachable!()
        }
    }
}
#[cfg(test)]
pub async fn connect_udp(target: SocketAddr, port: u16) -> Result<Wire> {
    dial_udp(target, port, false).await
}
pub async fn dial_udp(target: SocketAddr, port: u16, routed: bool) -> Result<Wire> {
    let sock = udp(client_bind(target, port)).or_else(|_| udp(client_bind(target, 0)))?;
    let mut ep = crate::udp::endpoint(sock, None, routed)?;
    let config = quic_client(routed)?;
    ep.set_default_client_config(config);
    let conn = ep.connect(target, auth::NAME)?.await?;
    Wire::quic(conn, ep, false).await
}
#[cfg(test)]
pub async fn connect_tcp(target: SocketAddr, port: u16) -> Result<Wire> {
    dial_tls(target, port, false).await
}
pub async fn dial_tls(target: SocketAddr, port: u16, auto: bool) -> Result<Wire> {
    let bind = client_bind(target, port);
    let listen = if port == 0 {
        None
    } else {
        listener(bind, true).ok()
    };
    let reverse = async {
        let Some(listener) = listen else {
            return std::future::pending().await;
        };
        loop {
            let (sock, addr) = listener.accept().await?;
            if canonical(addr).ip() == target.ip() {
                return Ok::<_, io::Error>(sock);
            }
        }
    };
    let outbound = async {
        loop {
            if let Ok(Ok(sock)) =
                timeout(Duration::from_millis(1300), dial(target, port, None)).await
            {
                return sock;
            }
            // Some platforms disallow sharing a port between listen and connect.
            if let Ok(Ok(sock)) =
                timeout(Duration::from_millis(950), TcpStream::connect(target)).await
            {
                return sock;
            }
            sleep(Duration::from_millis(240)).await;
        }
    };
    let sock = tokio::select! {s=reverse=>s?,s=outbound=>s};
    Wire::tls(sock, None, auto).await
}

#[cfg(test)]
mod tests {
    use super::*;

    async fn reserve_pair() -> (TcpListener, tokio::net::UdpSocket) {
        for _ in 0..64 {
            let tcp = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
            let addr = tcp.local_addr().unwrap();
            if let Ok(udp) = tokio::net::UdpSocket::bind(addr).await {
                return (tcp, udp);
            }
        }
        panic!("no free loopback TCP/UDP pair");
    }

    #[tokio::test]
    async fn palette_alpn_preserves_all_existing_display_and_resume_modes() {
        assert_eq!(auth::CURRENT, b"luma-direct/7");
        for (protocol, modern, displays, compact) in [
            (auth::CURRENT, true, true, true),
            (&b"luma-direct/6"[..], true, true, true),
            (auth::V5, true, true, false),
            (auth::V4, true, false, false),
            (&b"luma-direct/2"[..], false, false, false),
        ] {
            let service = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
            let target = service.local_addr().unwrap();
            let server = async {
                let (socket, _) = service.accept().await?;
                let mut settings = auth::server()?;
                settings.alpn_protocols = vec![protocol.to_vec()];
                Wire::tcp(socket, Some(Arc::new(settings))).await
            };
            let client = async { Wire::tcp(TcpStream::connect(target).await?, None).await };
            let (inbound, outbound) = timeout(Duration::from_secs(3), async {
                tokio::try_join!(server, client)
            })
            .await
            .unwrap()
            .unwrap();
            for wire in [inbound, outbound] {
                assert_eq!(wire.session_secret.is_some(), modern);
                assert_eq!(wire.displays, displays);
                assert_eq!(wire.compact, compact);
                assert_eq!(wire.indexed, protocol == auth::CURRENT);
            }
        }
    }

    #[tokio::test]
    async fn loopback_viewer_binds_only_loopback_and_honors_an_explicit_source() {
        use tokio::io::AsyncWriteExt;
        let ip: IpAddr = Ipv4Addr::LOCALHOST.into();
        let host = Listeners::with_socket(0, None, false, None, Some(ip)).unwrap();
        let endpoint = host.endpoint.as_ref().unwrap().local_addr().unwrap();
        let proposed = UdpSocket::bind((ip, 0))
            .unwrap()
            .local_addr()
            .unwrap()
            .port();
        for port in [proposed, 0] {
            let client = async {
                let mut wire = connect_udp(endpoint, port).await.unwrap();
                wire.tx.write_all(b"x").await.unwrap();
                wire
            };
            let (server, client) = timeout(Duration::from_secs(3), async {
                tokio::join!(host.accept(), client)
            })
            .await
            .unwrap();
            let bound = client.recovery_socket().unwrap().local_addr().unwrap();
            assert_eq!(bound, server.unwrap().peer);
            assert_eq!(bound.ip(), ip);
            if port != 0 {
                assert_eq!(bound.port(), port);
            }
        }
    }

    #[tokio::test]
    async fn explicit_reverse_target_receives_both_probes_from_the_listener_port() {
        let ip = Ipv4Addr::LOCALHOST;
        let (tcp, udp) = reserve_pair().await;
        let target = tcp.local_addr().unwrap();
        let bound = reserve_pair().await.0.local_addr().unwrap();
        let host = Listeners::with_socket(
            bound.port(),
            Some(parse(&target.to_string()).unwrap()),
            false,
            None,
            Some(ip.into()),
        )
        .unwrap();
        // No viewer dials the host. A successful inbound connection cannot
        // hide a missing reverse attempt or a silently rewritten target.
        let probes = async {
            let mut bytes = [0; 64];
            let (udp, tcp) = tokio::join!(udp.recv_from(&mut bytes), tcp.accept());
            let (len, sender) = udp.unwrap();
            assert_eq!(&bytes[..len], b"LD1");
            assert_eq!(sender, bound);
            assert_eq!(tcp.unwrap().1, bound);
        };
        tokio::select! {
            _ = host.accept() => panic!("a probe cannot complete a session"),
            result = timeout(Duration::from_secs(4), probes) => result.unwrap(),
        }
    }

    #[tokio::test]
    async fn explicit_tcp_viewer_can_complete_tls_on_a_reverse_connection() {
        let ip = Ipv4Addr::LOCALHOST;
        // Reserve the nominal host address without listening on it, so
        // the viewer cannot succeed by connecting in the usual direction.
        let closed = tcp((ip, 0).into(), false).unwrap();
        let nominal = closed.local_addr().unwrap().as_socket().unwrap();
        let viewer = TcpListener::bind((ip, 0))
            .await
            .unwrap()
            .local_addr()
            .unwrap();
        let reverse = async {
            let socket = punch_tcp(Some(viewer), 0, Some(ip.into())).await;
            let actual = socket.local_addr().unwrap();
            let server = Wire::tcp(socket, Some(Arc::new(auth::server().unwrap())))
                .await
                .unwrap();
            (server, actual)
        };
        let (client, (server, actual)) = timeout(Duration::from_secs(4), async {
            tokio::join!(connect_tcp(nominal, viewer.port()), reverse)
        })
        .await
        .unwrap();
        assert_eq!(client.unwrap().peer, actual);
        assert_eq!(server.peer, viewer);
    }
    #[tokio::test]
    async fn explicit_interface_constrains_both_listeners_and_recovery() {
        let pinned: IpAddr = Ipv4Addr::LOCALHOST.into();
        let listener = Listeners::with_socket(0, None, false, None, Some(pinned)).unwrap();
        assert_eq!(
            listener.tcp.as_ref().unwrap().local_addr().unwrap().ip(),
            pinned
        );
        let ep = listener.endpoint.as_ref().unwrap();
        assert_eq!(ep.local_addr().unwrap().ip(), pinned);
        let again = Listeners::with_socket(0, None, false, Some(ep.clone()), Some(pinned)).unwrap();
        assert_eq!(again.endpoint.unwrap().local_addr().unwrap().ip(), pinned);
        assert!(Listeners::with_socket(
            0,
            None,
            false,
            Some(ep.clone()),
            Some(Ipv6Addr::LOCALHOST.into())
        )
        .is_err());
        assert!(Listeners::with_socket(
            0,
            Some("[::1]:52100".parse().unwrap()),
            true,
            None,
            Some(pinned)
        )
        .is_err());
        assert!(
            Listeners::with_socket(0, None, true, None, Some(Ipv4Addr::UNSPECIFIED.into()))
                .is_err()
        );
        assert!(
            Listeners::with_socket(0, None, false, None, Some(Ipv4Addr::BROADCAST.into())).is_err()
        );
    }
    #[test]
    fn numeric_endpoint_only() {
        assert_eq!(parse("100.76.2.3").unwrap().port(), PORT);
        for peer in ["100.76.2.3", "192.168.1.2", "fd00::1"] {
            let endpoint = parse(peer).unwrap();
            assert_eq!(
                client_bind(endpoint, 49326),
                local(endpoint.is_ipv6(), 49326)
            );
            assert_eq!(client_bind(endpoint, 0), local(endpoint.is_ipv6(), 0));
        }
        // Never rewrite an old viewer's explicit source to the new default.
        assert_eq!(parse("100.76.2.3:49327").unwrap().port(), 49327);
        assert_eq!(parse("100.76.2.3:49326").unwrap().port(), 49326);
        assert_eq!(parse("[fd00::1]:5088").unwrap().port(), 5088);
        assert_eq!(parse("::1").unwrap().port(), PORT);
        for bad in [
            "example.com",
            "255.255.255.255",
            "0.0.0.0",
            "[::]:0",
            "224.0.0.1",
            "127.0.0.1:0",
        ] {
            assert!(parse(bad).is_err());
        }
    }
}
