//! The only spare TCP transport reuses the original native listener. A new
//! peer cannot log in here. Both ends must prove possession of this live
//! session's exporter, bound to the new TLS connection, before any packet.
use super::carrier;
use crate::auth;
use anyhow::{ensure, Result};
use quinn::{AsyncUdpSocket, Connection};
use std::{net::SocketAddr, sync::Arc, time::Duration};
use tokio::{
    net::{TcpListener, TcpStream},
    sync::{mpsc, Notify},
    time::{sleep, timeout},
};
use tokio_rustls::{TlsAcceptor, TlsConnector, TlsStream};

pub(super) type Channel = Arc<dyn AsyncUdpSocket>;

async fn authenticate(
    socket: TcpStream,
    host: bool,
    key: &[u8],
    local: SocketAddr,
    remote: SocketAddr,
    eof: Arc<Notify>,
) -> Result<Channel> {
    socket.set_nodelay(true)?;
    let mut tls: TlsStream<TcpStream> = if host {
        let mut c = auth::server()?;
        c.alpn_protocols = vec![auth::STANDBY.to_vec()];
        TlsAcceptor::from(Arc::new(c)).accept(socket).await?.into()
    } else {
        let mut c = auth::client();
        c.alpn_protocols = vec![auth::STANDBY.to_vec()];
        TlsConnector::from(Arc::new(c))
            .connect(auth::NAME.try_into()?, socket)
            .await?
            .into()
    };
    ensure!(
        tls.get_ref().1.alpn_protocol() == Some(auth::STANDBY),
        "备用通道协议不匹配"
    );
    const LABEL: &[u8] = b"EXPORTER-luma-direct-standby-binding-v8";
    let binding = match &mut tls {
        TlsStream::Server(s) => s.get_ref().1.export_keying_material([0; 32], LABEL, None)?,
        TlsStream::Client(s) => s.get_ref().1.export_keying_material([0; 32], LABEL, None)?,
    };
    let (mut rx, mut tx) = tokio::io::split(tls);
    auth::pair(&mut rx, &mut tx, host, key, &binding).await?;
    Ok(carrier::attach_notified(
        local,
        remote,
        Box::new(rx),
        Box::new(tx),
        eof,
    ))
}

pub(super) struct Standby {
    pub enabled: bool,
    pub request: Notify,
    pub listener: Option<Arc<TcpListener>>,
    pub local: SocketAddr,
}
impl Standby {
    pub async fn run(&self, conn: &Connection, tx: mpsc::Sender<Option<Channel>>) -> Result<()> {
        if !self.enabled {
            return std::future::pending().await;
        }
        let host = self.listener.is_some();
        let remote = conn.remote_address();
        let mut key = zeroize::Zeroizing::new([0; 32]);
        conn.export_keying_material(key.as_mut(), b"EXPORTER-luma-direct-standby-v8", &[])
            .map_err(|_| anyhow::anyhow!("无法验证备用路径"))?;
        let mut backoff = 300;
        loop {
            let socket = if let Some(listener) = &self.listener {
                let Ok((socket, peer)) = listener.accept().await else {
                    // A failed optional connection cannot stop healthy UDP.
                    sleep(Duration::from_millis(500)).await;
                    continue;
                };
                if peer.ip().to_canonical() != remote.ip().to_canonical() {
                    // Bounded work even in the presence of stale dial attempts.
                    sleep(Duration::from_millis(50)).await;
                    continue;
                }
                Some(socket)
            } else {
                self.request.notified().await;
                timeout(Duration::from_millis(1300), TcpStream::connect(remote))
                    .await
                    .ok()
                    .and_then(Result::ok)
            };
            if let Some(socket) = socket {
                let eof = Arc::new(Notify::new());
                if let Ok(Ok(channel)) = timeout(
                    Duration::from_secs(3),
                    authenticate(socket, host, key.as_ref(), self.local, remote, eof.clone()),
                )
                .await
                {
                    tx.send(Some(channel)).await?;
                    eof.notified().await;
                    tx.send(None).await?;
                    backoff = 300;
                }
            }
            sleep(Duration::from_millis(backoff)).await;
            backoff = if host { 300 } else { (backoff * 2).min(5000) };
        }
    }
}
