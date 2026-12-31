//! Ephemeral TLS 1.3 channels authenticated by an out-of-band explicit device or user credentials.
//! There is no DNS name or CA. A TLS handshake by itself grants no access.
//! A channel-bound SPAKE2 exchange with mutual key confirmation is mandatory
//! before profile exchange, consent or any capture / input is possible.
use crate::protocol::send;
use anyhow::{anyhow, ensure, Result};
use ring::hmac;
use rustls::{
    pki_types::{CertificateDer, PrivatePkcs8KeyDer, ServerName, UnixTime},
    ClientConfig, ServerConfig,
};
use spake2::{Ed25519Group, Identity, Password, Spake2};
use std::sync::Arc;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite};

pub const LABEL: &[u8] = b"EXPORTER-luma-direct-pair-v2";
// Only automatic peers offer an initial stream carrier. Explicit TCP,
// fixed interfaces and older clients keep their original TLS protocol.
pub const CARRIER: &[u8] = b"luma-carrier/8";
pub const STANDBY: &[u8] = b"luma-backup/8";
pub const ROUTED: &[u8] = b"luma-direct/8";
// Only v7 peers understand indexed spans and references to previous tiles.
pub const CURRENT: &[u8] = b"luma-direct/7";
pub const V6: &[u8] = b"luma-direct/6";
pub const V5: &[u8] = b"luma-direct/5";
pub const V4: &[u8] = b"luma-direct/4";
pub const SESSION: &[u8] = b"EXPORTER-luma-direct-session-v4";
const ALPN: &[u8] = b"luma-direct/2";
pub const NAME: &str = "luma.invalid";

fn protocols() -> Vec<Vec<u8>> {
    [CURRENT, V6, V5, V4, ALPN].map(<[u8]>::to_vec).into()
}

#[derive(Debug)]
struct EphemeralPeer(Arc<rustls::crypto::CryptoProvider>);
impl rustls::client::danger::ServerCertVerifier for EphemeralPeer {
    fn verify_server_cert(
        &self,
        cert: &CertificateDer<'_>,
        _: &[CertificateDer<'_>],
        _: &ServerName<'_>,
        _: &[u8],
        _: UnixTime,
    ) -> std::result::Result<rustls::client::danger::ServerCertVerified, rustls::Error> {
        if cert.is_empty() {
            return Err(rustls::Error::NoCertificatesPresented);
        }
        Ok(rustls::client::danger::ServerCertVerified::assertion())
    }
    fn verify_tls12_signature(
        &self,
        _: &[u8],
        _: &CertificateDer<'_>,
        _: &rustls::DigitallySignedStruct,
    ) -> std::result::Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        Err(rustls::Error::General("TLS 1.3 required".into()))
    }
    fn verify_tls13_signature(
        &self,
        msg: &[u8],
        cert: &CertificateDer<'_>,
        signature: &rustls::DigitallySignedStruct,
    ) -> std::result::Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        rustls::crypto::verify_tls13_signature(
            msg,
            cert,
            signature,
            &self.0.signature_verification_algorithms,
        )
    }
    fn supported_verify_schemes(&self) -> Vec<rustls::SignatureScheme> {
        self.0.signature_verification_algorithms.supported_schemes()
    }
}

#[allow(deprecated)] // ring supports both native and MinGW targets
pub(crate) fn crypto() -> Arc<rustls::crypto::CryptoProvider> {
    Arc::new(rustls::crypto::ring::default_provider())
}
pub fn server() -> Result<ServerConfig> {
    let generated = rcgen::generate_simple_self_signed(vec![NAME.to_owned()])?;
    let mut c = ServerConfig::builder_with_provider(crypto())
        .with_protocol_versions(&[&rustls::version::TLS13])?
        .with_no_client_auth()
        .with_single_cert(
            vec![generated.cert.der().clone()],
            PrivatePkcs8KeyDer::from(generated.signing_key.serialize_der()).into(),
        )?;
    c.alpn_protocols = protocols();
    c.send_tls13_tickets = 0;
    Ok(c)
}
pub fn client() -> ClientConfig {
    let provider = crypto();
    let mut c = ClientConfig::builder_with_provider(provider.clone())
        .with_protocol_versions(&[&rustls::version::TLS13])
        .expect("ring TLS13")
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(EphemeralPeer(provider)))
        .with_no_client_auth();
    c.alpn_protocols = protocols();
    c.resumption = rustls::client::Resumption::disabled();
    c
}
pub fn pin() -> u32 {
    use ring::rand::{SecureRandom, SystemRandom};
    let random = SystemRandom::new();
    let mut b = [0u8; 4];
    loop {
        if random.fill(&mut b).is_err() {
            return 0;
        }
        let n = u32::from_le_bytes(b);
        if n < 4_230_000_000 {
            return n % 90_000_000 + 10_000_000;
        }
    }
}
pub async fn pair<R: AsyncRead + Unpin, W: AsyncWrite + Unpin>(
    rx: &mut R,
    tx: &mut W,
    host: bool,
    credential: &[u8],
    binding: &[u8],
) -> Result<()> {
    ensure!(!credential.is_empty(), "未提供凭据");
    let p = Password::new(credential);
    let viewer = Identity::new(b"luma-viewer-v2");
    let screen = Identity::new(binding);
    let (state, out) = if host {
        Spake2::<Ed25519Group>::start_b(&p, &viewer, &screen)
    } else {
        Spake2::<Ed25519Group>::start_a(&p, &viewer, &screen)
    };
    send(tx, &out).await?;
    let mut other = vec![0; out.len()];
    rx.read_exact(&mut other).await?;
    let secret = zeroize::Zeroizing::new(state.finish(&other).map_err(|_| anyhow!("配对失败"))?);
    let key = hmac::Key::new(hmac::HMAC_SHA256, &secret);
    let (ours, theirs) = if host {
        (b"host".as_slice(), b"viewer".as_slice())
    } else {
        (b"viewer".as_slice(), b"host".as_slice())
    };
    send(tx, hmac::sign(&key, ours).as_ref()).await?;
    let mut proof = [0; 32];
    rx.read_exact(&mut proof).await?;
    hmac::verify(&key, theirs, &proof).map_err(|_| anyhow!("配对码不匹配"))
}

#[cfg(test)]
mod tests {
    use super::*;
    async fn simulated(pin: &str, binding: u8) -> (Result<()>, Result<()>) {
        let (a, b) = tokio::io::duplex(1024);
        let (mut ar, mut aw) = tokio::io::split(a);
        let (mut br, mut bw) = tokio::io::split(b);
        let ctx = [binding; 32];
        tokio::join!(
            pair(&mut ar, &mut aw, false, pin.as_bytes(), &ctx),
            pair(&mut br, &mut bw, true, b"12345678", &[1; 32])
        )
    }
    #[tokio::test]
    async fn mutual_confirmation() {
        let (a, b) = simulated("12345678", 1).await;
        assert!(a.is_ok() && b.is_ok());
        for (pin, binding) in [("12345679", 1), ("12345678", 2)] {
            let (a, b) = simulated(pin, binding).await;
            assert!(a.is_err() && b.is_err());
        }
    }
}
