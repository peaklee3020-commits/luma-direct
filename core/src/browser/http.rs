//! A local TLS 1.3 listener serving only the bundled viewer and two
//! same-origin POST endpoints. It never resolves a hostname or serves files.
use super::{
    links::{Grant, Links},
    request::{parse, BadRequest, Offer, Route},
};
use crate::protocol::{Config, AUDIO, SHARP, VIEW_ONLY};
use anyhow::{ensure, Result};
use rustls::{
    pki_types::{CertificateDer, PrivatePkcs8KeyDer},
    ServerConfig,
};
use std::{
    io::ErrorKind,
    net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr},
    sync::{
        atomic::{AtomicU32, Ordering::Relaxed},
        Arc,
    },
    time::Duration,
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::{TcpListener, TcpStream},
    sync::{mpsc, watch, OwnedSemaphorePermit, Semaphore},
    task::JoinSet,
    time::timeout,
};
use tokio_rustls::{server::TlsStream, TlsAcceptor};
use zeroize::Zeroizing;

pub const PORT: u16 = 49329;
const JSON: &str = "application/json";
const BAD_REQUEST: &[u8] = br#"{"error":"invalid_request"}"#;
const BAD_ORIGIN: &[u8] = br#"{"error":"invalid_origin"}"#;
const BAD_TYPE: &[u8] = br#"{"error":"invalid_content_type"}"#;
const BUSY: &[u8] = br#"{"error":"busy"}"#;
const INVALID: &[u8] = br#"{"error":"invalid_link"}"#;
const INCOMPATIBLE: &[u8] = br#"{"error":"incompatible"}"#;
const PAGE: &[u8] = include_bytes!("client/index.html");
const CSS: &[u8] = concat!(
    include_str!("client/app.css"),
    "\n",
    include_str!("client/controls.css")
)
.as_bytes();
const JS: &[u8] = concat!(
    include_str!("client/gestures.js"),
    "\n",
    include_str!("client/mouse.js"),
    "\n",
    include_str!("client/controls.js"),
    "\n",
    include_str!("client/detail.js"),
    "\n",
    include_str!("client/paths.js"),
    "\n",
    include_str!("client/app.js")
)
.as_bytes();
const PIXELS: &[u8] = include_bytes!("client/pixels.js");
const LIMIT: usize = 12 * 1024;
type Stream = TlsStream<TcpStream>;

// Aggregate progress through the local HTTPS handshake. No IP, link
// identity, request body, or other client data is retained here.
#[derive(Default)]
pub(crate) struct Activity {
    tcp: AtomicU32,
    tls: AtomicU32,
    pages: AtomicU32,
    verified: AtomicU32,
    denied: AtomicU32,
    offers: AtomicU32,
    busy: AtomicU32,
}
#[repr(C)]
pub struct WebStats {
    pub tcp: u32,
    pub tls: u32,
    pub pages: u32,
    pub verified: u32,
    pub denied: u32,
    pub offers: u32,
    pub busy: u32,
}
impl Activity {
    pub(crate) fn snapshot(&self) -> WebStats {
        WebStats {
            tcp: self.tcp.load(Relaxed),
            tls: self.tls.load(Relaxed),
            pages: self.pages.load(Relaxed),
            verified: self.verified.load(Relaxed),
            denied: self.denied.load(Relaxed),
            offers: self.offers.load(Relaxed),
            busy: self.busy.load(Relaxed),
        }
    }
}

pub struct Pending {
    pub local: IpAddr,
    pub remote: IpAddr,
    pub grant: Grant,
    pub offer: Offer,
    pub config: Config,
    stream: Stream,
    slot: OwnedSemaphorePermit,
}

async fn respond(stream: &mut Stream, code: &str, mime: &str, body: &[u8]) -> Result<()> {
    let header=format!(
        "HTTP/1.1 {code}\r\nContent-Type: {mime}; charset=utf-8\r\nContent-Length: {}\r\n\
         Connection: close\r\nCache-Control: no-store, max-age=0\r\nX-Content-Type-Options: nosniff\r\n\
         Referrer-Policy: no-referrer\r\nX-Frame-Options: DENY\r\n\
         Cross-Origin-Resource-Policy: same-origin\r\nCross-Origin-Opener-Policy: same-origin\r\n\
         Permissions-Policy: camera=(), microphone=(), geolocation=(), display-capture=()\r\n\
         Content-Security-Policy: default-src 'none'; style-src 'self'; script-src 'self'; worker-src 'self'; connect-src 'self'; \
         img-src 'self' data:; media-src 'self' blob:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n\r\n",
         body.len());
    stream.write_all(header.as_bytes()).await?;
    stream.write_all(body).await?;
    stream.flush().await?;
    let _ = stream.shutdown().await;
    Ok(())
}
impl Pending {
    // Release the TCP stream after answering, but keep the media slot
    // reserved until ICE succeeds or the attempt is abandoned.
    pub async fn answer(
        mut self,
        answer: &str,
        direct: Option<&str>,
    ) -> Result<OwnedSemaphorePermit> {
        let response = serde_json::to_vec(&serde_json::json!({
            "sdp":answer,"paths":self.offer.paths,"direct":direct,"viewOnly":self.config.flags & VIEW_ONLY!=0,"detail":self.config.flags & SHARP!=0,
            "audio":self.config.flags&AUDIO!=0, "fps":self.config.fps,"edge":self.config.max_edge
        }))?;
        timeout(
            Duration::from_secs(3),
            respond(&mut self.stream, "200 OK", JSON, &response),
        )
        .await??;
        Ok(self.slot)
    }
    async fn reject(mut self, code: &str, body: &[u8]) {
        let _ = timeout(
            Duration::from_secs(1),
            respond(&mut self.stream, code, JSON, body),
        )
        .await;
    }
    pub async fn incompatible(self) {
        self.reject("422 Unprocessable Content", INCOMPATIBLE).await;
    }
    pub async fn busy(self) {
        self.reject("409 Conflict", BUSY).await;
    }
    pub async fn revoked(self) {
        self.reject("403 Forbidden", INVALID).await;
    }
}
// Closing TCP with unread POST bytes can reset the connection before
// the browser sees a 400 or 403. Only drain an already bounded length.
async fn discard_body(stream: &mut Stream, remaining: usize) {
    if remaining > 0 {
        let _ = timeout(
            Duration::from_millis(750),
            tokio::io::copy(&mut stream.take(remaining as u64), &mut tokio::io::sink()),
        )
        .await;
    }
}

async fn accept(
    tcp: TcpStream,
    tls: TlsAcceptor,
    links: watch::Receiver<Arc<Links>>,
    host: Config,
    slot: Arc<Semaphore>,
    activity: Arc<Activity>,
) -> Result<Option<Pending>> {
    let mut local = tcp.local_addr()?;
    local.set_ip(local.ip().to_canonical());
    let remote = tcp.peer_addr()?.ip().to_canonical();
    tcp.set_nodelay(true)?;
    let mut stream = tls.accept(tcp).await?;
    activity.tls.fetch_add(1, Relaxed);
    let mut header = Zeroizing::new(vec![0u8; LIMIT]);
    let mut n = 0;
    let end = loop {
        let size = stream.read(&mut header[n..]).await?;
        ensure!(size > 0, "incomplete request");
        let first = n.saturating_sub(3);
        n += size;
        if let Some(i) = header[first..n].windows(4).position(|w| w == b"\r\n\r\n") {
            break first + i + 4;
        }
        ensure!(n < LIMIT, "header too long");
    };
    let req = match parse(&header[..end], local) {
        Ok(req) => req,
        Err(reason) => {
            let (len, body) = match reason {
                BadRequest::Malformed => (0, BAD_REQUEST),
                BadRequest::Origin(len) => (len, BAD_ORIGIN),
                BadRequest::ContentType(len) => (len, BAD_TYPE),
            };
            discard_body(&mut stream, len.saturating_sub(n - end)).await;
            respond(&mut stream, "400 Bad Request", JSON, body).await?;
            return Ok(None);
        }
    };
    match req.route {
        Route::Page => {
            respond(&mut stream, "200 OK", "text/html", PAGE).await?;
            activity.pages.fetch_add(1, Relaxed);
        }
        Route::Style => respond(&mut stream, "200 OK", "text/css", CSS).await?,
        Route::Script => respond(&mut stream, "200 OK", "text/javascript", JS).await?,
        Route::Pixels => respond(&mut stream, "200 OK", "text/javascript", PIXELS).await?,
        Route::Info | Route::Offer => {
            ensure!(n - end <= req.len, "multiple requests");
            let Some(grant) = req.token.and_then(|token| links.borrow().authorize(token)) else {
                activity.denied.fetch_add(1, Relaxed);
                discard_body(&mut stream, req.len - (n - end)).await;
                respond(&mut stream, "403 Forbidden", JSON, INVALID).await?;
                return Ok(None);
            };
            let mut body = Zeroizing::new(vec![0u8; req.len]);
            body[..n - end].copy_from_slice(&header[end..n]);
            stream.read_exact(&mut body[n - end..]).await?;
            // A request authenticated just before the vault was saved may
            // still have been waiting for its body or a slow TLS record.
            if !links.borrow().permits(&grant) {
                activity.denied.fetch_add(1, Relaxed);
                respond(&mut stream, "403 Forbidden", JSON, INVALID).await?;
                return Ok(None);
            }
            if req.route == Route::Info {
                activity.verified.fetch_add(1, Relaxed);
                let info = serde_json::to_vec(&serde_json::json!({
                    "name":grant.name,"viewOnly":grant.view_only || host.flags & VIEW_ONLY!=0,
                    "detail":host.flags & SHARP!=0, "maxFps":host.fps,
                    "platform":host.platform,"maxEdge":host.max_edge, "audio":host.flags&AUDIO!=0,
                    "paths":if local.ip().is_loopback() || remote.is_loopback() {0} else {1},
                    "stun":!local.ip().is_loopback() && !remote.is_loopback() && std::env::var_os("LUMA_STUN_SERVER").is_none(),
                    "busy":slot.is_closed() || slot.available_permits()==0,
                }))?;
                respond(&mut stream, "200 OK", JSON, &info).await?;
            } else {
                // Only a verified link may learn whether the host is busy.
                // Never queue a second controller behind a live connection.
                let Ok(slot) = slot.try_acquire_owned() else {
                    activity.busy.fetch_add(1, Relaxed);
                    respond(&mut stream, "409 Conflict", JSON, BUSY).await?;
                    return Ok(None);
                };
                let Ok(offer) = Offer::decode(&body) else {
                    respond(&mut stream, "422 Unprocessable Content", JSON, INCOMPATIBLE).await?;
                    return Ok(None);
                };
                let config = offer.config(host, grant.view_only)?;
                activity.offers.fetch_add(1, Relaxed);
                return Ok(Some(Pending {
                    local: local.ip(),
                    remote,
                    offer,
                    grant,
                    config,
                    stream,
                    slot,
                }));
            }
        }
    }
    Ok(None)
}

pub struct Gateway {
    activity: Arc<Activity>,
    listener: TcpListener,
    filter: Option<IpAddr>,
    tls: TlsAcceptor,
    certificate: Vec<u8>,
    host: Config,
    slot: Arc<Semaphore>,
    tasks: JoinSet<()>,
}
impl Gateway {
    fn tls(links: &Links) -> Result<(TlsAcceptor, Vec<u8>)> {
        let (cert, key) = links
            .tls_identity()
            .ok_or_else(|| anyhow::anyhow!("缺少本地 HTTPS 证书"))?;
        let mut config = ServerConfig::builder_with_provider(crate::auth::crypto())
            .with_protocol_versions(&[&rustls::version::TLS13])?
            .with_no_client_auth()
            .with_single_cert(
                vec![CertificateDer::from(cert.clone())],
                PrivatePkcs8KeyDer::from(key).into(),
            )?;
        config.alpn_protocols = vec![b"http/1.1".to_vec()];
        config.send_tls13_tickets = 0;
        Ok((Arc::new(config).into(), cert))
    }
    pub fn refresh(&mut self, links: &Links) -> Result<()> {
        if links.certificate() != Some(self.certificate.as_slice()) {
            (self.tls, self.certificate) = Self::tls(links)?;
        }
        Ok(())
    }
    pub fn open(
        links: &Links,
        host: Config,
        bind: Option<IpAddr>,
        filter: Option<IpAddr>,
        port: u16,
        slot: Arc<Semaphore>,
        activity: Arc<Activity>,
    ) -> Result<Self> {
        let (tls, certificate) = Self::tls(links)?;
        let bind = bind.or_else(|| filter.filter(IpAddr::is_loopback));
        let open = |ip| crate::net::listener(SocketAddr::new(ip, port), false);
        let listener = if let Some(ip) = bind {
            open(ip)?
        } else {
            open(Ipv6Addr::UNSPECIFIED.into()).or_else(|_| open(Ipv4Addr::UNSPECIFIED.into()))?
        };
        Ok(Self {
            activity,
            listener,
            tls,
            certificate,
            filter,
            host,
            slot,
            tasks: JoinSet::new(),
        })
    }
    // Box the accepted offer so the channel doesn't preallocate a block
    // of TLS connection states just to pass one pending request.
    pub async fn serve(
        &mut self,
        offers: mpsc::Sender<Box<Pending>>,
        links: watch::Receiver<Arc<Links>>,
    ) -> Result<()> {
        loop {
            tokio::select! {
                biased;
                Some(_)=self.tasks.join_next(), if !self.tasks.is_empty()=>{}
                incoming=self.listener.accept()=>{
                    let (tcp,from)=match incoming {
                        Ok(pair)=>pair,
                        // An abandoned connection is not a listener failure.
                        Err(e) if matches!(e.kind(), ErrorKind::ConnectionAborted |
                            ErrorKind::ConnectionReset | ErrorKind::Interrupted) =>continue,
                        Err(e)=>return Err(e.into()),
                    };
                    if self.tasks.len()>=12 || self.filter.is_some_and(|ip|ip!=from.ip().to_canonical()){continue;}
                    self.activity.tcp.fetch_add(1, Relaxed);
                    let task=accept(tcp,self.tls.clone(),links.clone(),self.host,self.slot.clone(),self.activity.clone());
                    let offers = offers.clone();
                    self.tasks.spawn(async move {
                        if let Ok(Ok(Some(p)))=timeout(Duration::from_secs(5),task).await {
                            if let Err(e) = offers.try_send(Box::new(p)) {
                                e.into_inner().busy().await;
                            }
                        }
                    });
                }
            }
        }
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use rustls::{pki_types::ServerName, ClientConfig, RootCertStore};
    use tokio_rustls::TlsConnector;

    pub(crate) struct Browser {
        pub addr: SocketAddr,
        client: TlsConnector,
        token: String,
    }

    impl Browser {
        pub fn new(addr: SocketAddr, links: &Links, token: String) -> Self {
            assert!(addr.ip().is_loopback());
            let mut roots = RootCertStore::empty();
            let (der, _) = links.tls_identity().unwrap();
            roots.add(der.into()).unwrap();
            let mut cfg = ClientConfig::builder_with_provider(crate::auth::crypto())
                .with_protocol_versions(&[&rustls::version::TLS13])
                .unwrap()
                .with_root_certificates(roots)
                .with_no_client_auth();
            cfg.alpn_protocols = vec![b"h2".to_vec(), b"http/1.1".to_vec()];
            Self {
                addr,
                client: TlsConnector::from(Arc::new(cfg)),
                token,
            }
        }

        pub(crate) async fn connect(&self) -> Result<tokio_rustls::client::TlsStream<TcpStream>> {
            let tcp = TcpStream::connect(self.addr).await?;
            Ok(self
                .client
                .connect(ServerName::IpAddress(self.addr.ip().into()), tcp)
                .await?)
        }

        pub(crate) async fn request(&self, path: &str, token: Option<&str>) -> String {
            let addr = self.addr;
            let req = if let Some(token) = token {
                let payload = serde_json::json!({"sdp":crate::browser::rtc::tests::offer(),"edge":1920,"fps":60,"platform":2,"audio":true}).to_string();
                format!("POST /v1/{path} HTTP/1.1\r\nHost: {addr}\r\nOrigin: https://{addr}\r\nSec-Fetch-Site: same-origin\r\nAuthorization: Bearer {token}\r\nContent-Type: application/json\r\nContent-Length: {}\r\n\r\n{payload}",payload.len())
            } else {
                format!("GET {path} HTTP/1.1\r\nHost: {addr}\r\nConnection: keep-alive\r\nSec-Fetch-Mode: navigate\r\nSec-Fetch-Site: none\r\n\r\n")
            };
            self.exchange(&req).await
        }

        async fn exchange(&self, req: &str) -> String {
            timeout(Duration::from_secs(5), async {
                let mut tls = self.connect().await.unwrap();
                assert_eq!(tls.get_ref().1.alpn_protocol(), Some(&b"http/1.1"[..]));
                for chunk in req.as_bytes().chunks(47) {
                    tls.write_all(chunk).await.unwrap();
                }
                let mut reply = String::new();
                tls.read_to_string(&mut reply).await.unwrap();
                reply
            })
            .await
            .unwrap()
        }

        pub async fn assert_status(&self, busy: bool) {
            let info = self.request("info", Some(&self.token)).await;
            assert!(info.starts_with("HTTP/1.1 200"));
            assert!(info.contains("Temporary reader") && !info.contains(&self.token));
            assert!(info.contains(&format!("\"busy\":{busy}")));
            for path in ["offer", "info"] {
                let bad = self.request(path, Some(&"0".repeat(64))).await;
                assert!(bad.starts_with("HTTP/1.1 403"));
                assert!(bad.ends_with(r#"{"error":"invalid_link"}"#));
                assert!(!bad.contains("busy") && !bad.contains("Temporary reader"));
            }
            if busy {
                let blocked = self.request("offer", Some(&self.token)).await;
                assert!(blocked.starts_with("HTTP/1.1 409"));
                assert!(blocked.ends_with(r#"{"error":"busy"}"#));
                assert!(!blocked.contains("sdp") && !blocked.contains("Temporary reader"));
            }
        }

        pub async fn assert_page(&self) {
            for path in ["/", "/app.css", "/app.js", "/pixels.js"] {
                let page = self.request(path, None).await;
                assert!(page.starts_with("HTTP/1.1 200") && !page.contains(&self.token));
            }
        }
    }

    fn local_gateway(web: &Links, slot: Arc<Semaphore>) -> Gateway {
        let ip = IpAddr::V4(Ipv4Addr::LOCALHOST);
        Gateway::open(
            web,
            Config {
                platform: 1,
                max_edge: 3840,
                fps: 120,
                mbps: 150,
                flags: AUDIO,
                codec: 0,
            },
            Some(ip),
            Some(ip),
            0,
            slot,
            Arc::default(),
        )
        .unwrap()
    }

    #[tokio::test]
    async fn mobile_header_errors_are_distinct_from_authentication_and_occupancy() {
        let (web, token) = Links::loopback_reader();
        let slot = Arc::new(Semaphore::new(1));
        let active = slot.clone().try_acquire_owned().unwrap();
        let mut gateway = local_gateway(&web, slot);
        let addr = gateway.listener.local_addr().unwrap();
        let browser = Browser::new(addr, &web, token);
        let (tx, _offers) = mpsc::channel(1);
        let (_source, links) = watch::channel(Arc::new(web));
        let serve = tokio::spawn(async move { gateway.serve(tx, links).await });

        let info = format!(
            "POST /v1/info HTTP/1.1\r\nHost: {addr}\r\nOrigin: https://{addr}\r\n\
             Sec-Fetch-Site: same-origin\r\nContent-Type: application/json; charset=UTF-8\r\n\
             Authorization: Bearer {}\r\nContent-Length: 2\r\n\r\n{{}}",
            browser.token
        );
        for (bad, reason) in [
            (
                info.replace(&format!("https://{addr}"), "null"),
                "invalid_origin",
            ),
            (info.replace("UTF-8", "UTF-16"), "invalid_content_type"),
            (info.replace("2\r\n\r\n{}", "0\r\n\r\n"), "invalid_request"),
        ] {
            let response = browser.exchange(&bad).await;
            assert!(response.starts_with("HTTP/1.1 400"));
            assert!(response.ends_with(&format!(r#"{{"error":"{reason}"}}"#)));
            assert!(!response.contains("busy") && !response.contains(&browser.token));
        }
        let denied = browser.exchange(&info.replace(&browser.token, "no")).await;
        assert!(denied.starts_with("HTTP/1.1 403") && !denied.contains("busy"));
        let summary = browser.exchange(&info).await;
        assert!(summary.starts_with("HTTP/1.1 200") && summary.contains(r#""busy":true"#));
        let offer = info.replace("/v1/info", "/v1/offer");
        let busy = browser.exchange(&offer).await;
        assert!(busy.starts_with("HTTP/1.1 409") && busy.ends_with(r#"{"error":"busy"}"#));
        drop(active);
        let incompatible = browser.exchange(&offer).await;
        assert!(incompatible.starts_with("HTTP/1.1 422"));
        serve.abort();
        let _ = serve.await;
    }

    #[cfg(target_os = "macos")]
    #[tokio::test]
    async fn webkit_can_verify_the_link_while_another_viewer_is_connected() {
        check_webkit_entry(true).await;
    }

    #[cfg(target_os = "macos")]
    #[tokio::test]
    async fn webkit_shows_quality_choices_before_requesting_a_desktop() {
        check_webkit_entry(false).await;
    }

    #[cfg(target_os = "macos")]
    async fn check_webkit_entry(busy: bool) {
        use std::io::Write;
        use std::process::{Command, Stdio};

        let (web, token) = Links::loopback_reader();
        let slot = Arc::new(Semaphore::new(1));
        let _active = busy.then(|| slot.clone().try_acquire_owned().unwrap());
        let mut gateway = local_gateway(&web, slot.clone());
        let addr = gateway.listener.local_addr().unwrap();
        assert!(addr.ip().is_loopback());
        let fixture = serde_json::to_vec(&serde_json::json!({
            "port": addr.port(), "token": token, "certificate": gateway.certificate, "busy": busy,
        }))
        .unwrap();
        let activity = gateway.activity.clone();
        let (tx, _offers) = mpsc::channel(1);
        let (_source, links) = watch::channel(Arc::new(web));
        let serve = tokio::spawn(async move { gateway.serve(tx, links).await });

        // The temporary capability travels only over a private pipe. WebKit
        // pins this test gateway's certificate and uses a nonpersistent store.
        let status = tokio::task::spawn_blocking(move || {
            let mut browser = Command::new("/usr/bin/swift")
                .arg("tests/browser-origin.swift")
                .stdin(Stdio::piped())
                .spawn()
                .unwrap();
            browser.stdin.take().unwrap().write_all(&fixture).unwrap();
            browser.wait().unwrap()
        })
        .await
        .unwrap();
        serve.abort();
        let _ = serve.await;
        let seen = activity.snapshot();
        assert!(status.success());
        assert!(seen.pages >= 1 && seen.verified >= 1);
        assert_eq!((seen.denied, seen.busy, seen.offers), (0, 0, 0));
        assert_eq!(slot.available_permits(), usize::from(!busy));
    }

    #[tokio::test]
    async fn grant_required_for_https_offer_even_with_a_trusted_certificate() {
        let (web, token) = Links::loopback_reader();
        let ip = IpAddr::V4(Ipv4Addr::LOCALHOST);
        let slot = Arc::new(Semaphore::new(1));
        let mut gateway = local_gateway(&web, slot.clone());
        let activity = gateway.activity.clone();
        let browser = Browser::new(gateway.listener.local_addr().unwrap(), &web, token);
        let (tx, mut offers) = mpsc::channel(1);
        let (_source, links) = watch::channel(Arc::new(web));
        let serve = tokio::spawn(async move { gateway.serve(tx, links).await });

        browser.assert_status(false).await;
        let sample = activity.snapshot();
        assert_eq!(
            (
                sample.tcp,
                sample.tls,
                sample.pages,
                sample.verified,
                sample.denied
            ),
            (3, 3, 0, 1, 2)
        );
        // Two valid offers race. The second cannot start negotiation.
        let negotiate = async {
            let p = timeout(Duration::from_secs(3), offers.recv())
                .await
                .unwrap()
                .unwrap();
            assert_eq!(p.remote, ip);
            assert_eq!(p.local, ip);
            assert_eq!(p.grant.index, 0);
            assert_eq!(p.config.flags & VIEW_ONLY, VIEW_ONLY);
            browser.assert_status(true).await;
            p.answer("fixture", None).await.unwrap()
        };
        let (a, b, ice) = tokio::join!(
            browser.request("offer", Some(&browser.token)),
            browser.request("offer", Some(&browser.token)),
            negotiate,
        );
        let (answer, busy) = if a.starts_with("HTTP/1.1 200") {
            (a, b)
        } else {
            (b, a)
        };
        assert!(answer.contains("\"sdp\":\"fixture\"") && answer.contains("\"viewOnly\":true"));
        assert!(busy.starts_with("HTTP/1.1 409"));
        // ICE still owns the slot after the HTTPS response has ended.
        browser.assert_status(true).await;
        browser.assert_page().await;
        drop(ice);
        browser.assert_status(false).await;
        slot.close();
        browser.assert_status(true).await;
        let sample = activity.snapshot();
        assert_eq!(sample.tcp, sample.tls);
        assert_eq!(sample.pages, 1);
        assert_eq!(sample.offers, 1);
        assert_eq!(sample.busy, 4);
        // With an invalidated link, a browser can still be writing the
        // last POST bytes in another TLS record. Do not reset it mid-write.
        let addr = browser.addr;
        let mut slow = browser.connect().await.unwrap();
        let header = format!(
            "POST /v1/offer HTTP/1.1\r\nHost: {addr}\r\nOrigin: https://{addr}\r\n\
            Content-Type: application/json\r\nContent-Length: 2\r\n\
            Authorization: Bearer {}\r\n\r\n{{",
            "0".repeat(64)
        );
        slow.write_all(header.as_bytes()).await.unwrap();
        slow.flush().await.unwrap();
        assert!(timeout(Duration::from_millis(30), slow.read_u8())
            .await
            .is_err());
        slow.write_all(b"}").await.unwrap();
        let mut denied = String::new();
        slow.read_to_string(&mut denied).await.unwrap();
        assert!(denied.starts_with("HTTP/1.1 403"));
        assert!(denied.ends_with(r#"{"error":"invalid_link"}"#));
        serve.abort();
        let _ = serve.await;
    }
}
