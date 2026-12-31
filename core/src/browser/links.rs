//! Browser link capabilities stay in the host's OS vault. Their lifecycle is
//! independent of the native password and device-pairing policy.
use crate::access::Vault;
use rcgen::{CertificateParams, DnType, ExtendedKeyUsagePurpose, KeyPair, KeyUsagePurpose};
use ring::{
    digest::{digest, SHA256},
    rand::{SecureRandom, SystemRandom},
};
use rustls::{
    crypto::ring::sign::any_supported_type,
    pki_types::{CertificateDer, PrivatePkcs8KeyDer},
    sign::CertifiedKey,
};
use std::{
    ffi::{c_char, CStr},
    net::{IpAddr, Ipv4Addr, Ipv6Addr},
    sync::Arc,
    time::{Duration, SystemTime, UNIX_EPOCH},
};
use subtle::ConstantTimeEq;
use zeroize::Zeroizing;

const LIMIT: usize = 8;
const MAX_NAME: usize = 103;
const MAX_CERT: usize = 3072;
const MAX_KEY: usize = 256;
const VERSION: &[u8] = b"WEB\x01";
const TOKEN: usize = 32;
type Secret = Zeroizing<[u8; TOKEN]>;

#[derive(Clone)]
pub struct Grant {
    pub index: u32,
    pub name: String,
    pub view_only: bool,
    // Session-local capability identity. Never use a mutable row number
    // or keep the bearer token in a long-running WebRTC connection.
    lease: Arc<()>,
}

#[derive(Clone, PartialEq, Eq)]
struct Link {
    name: String,
    enabled: bool,
    view_only: bool,
    token: Secret,
    lease: Arc<()>,
}

#[derive(Clone, PartialEq, Eq)]
struct Identity {
    cert: Vec<u8>,
    key: Zeroizing<Vec<u8>>,
}
impl Identity {
    fn current() -> Option<Self> {
        let interfaces = if_addrs::get_if_addrs().ok()?;
        let ips = interfaces
            .into_iter()
            .filter(|i| !i.is_link_local() && !i.ip().is_unspecified() && !i.ip().is_multicast())
            .map(|i| i.ip());
        Self::issue(ips)
    }

    fn issue(ips: impl IntoIterator<Item = IpAddr>) -> Option<Self> {
        let mut ips: Vec<_> = ips.into_iter().collect();
        ips.extend([
            IpAddr::V4(Ipv4Addr::LOCALHOST),
            IpAddr::V6(Ipv6Addr::LOCALHOST),
        ]);
        ips.sort_unstable();
        ips.dedup();
        let names = std::iter::once("localhost".to_owned())
            .chain(ips.iter().map(ToString::to_string))
            .collect::<Vec<_>>();
        let mut params = CertificateParams::new(names).ok()?;
        params
            .distinguished_name
            .push(DnType::CommonName, "Luma Direct");
        // A small allowance for clock skew. Renewal changes the local
        // identity and its fingerprint without invalidating shared links.
        let now = SystemTime::now().duration_since(UNIX_EPOCH).ok()?;
        let day = Duration::from_secs(86400);
        params.not_before = rcgen::date_time_ymd(1970, 1, 1) + now.saturating_sub(day);
        params.not_after = params.not_before + day * 366;
        params.key_usages = vec![KeyUsagePurpose::DigitalSignature];
        params.extended_key_usages = vec![ExtendedKeyUsagePurpose::ServerAuth];
        let pair = KeyPair::generate().ok()?;
        let cert = params.self_signed(&pair).ok()?.der().to_vec();
        let key = Zeroizing::new(pair.serialize_der());
        (cert.len() <= MAX_CERT && key.len() <= MAX_KEY).then_some(Self { cert, key })
    }

    fn matches(cert: &[u8], key: &[u8]) -> bool {
        let Ok(signer) = any_supported_type(&PrivatePkcs8KeyDer::from(key).into()) else {
            return false;
        };
        CertifiedKey::new(vec![CertificateDer::from(cert.to_vec())], signer)
            .keys_match()
            .is_ok()
    }
}

#[derive(Default, Clone, PartialEq, Eq)]
pub struct Links {
    entries: Vec<Link>,
    identity: Option<Identity>,
}

fn valid_name(name: &str) -> bool {
    (1..=MAX_NAME).contains(&name.len())
        && name == name.trim()
        && !name.chars().any(|c| {
            c.is_control()
                || matches!(
                    c,
                    '\u{061c}' | '\u{200b}'..='\u{200f}' | '\u{2028}'..='\u{202e}'
                        | '\u{2066}'..='\u{2069}' | '\u{feff}'
                )
        })
}

fn hex_digit(c: u8) -> Option<u8> {
    match c {
        b'0'..=b'9' => Some(c - b'0'),
        b'a'..=b'f' => Some(c - b'a' + 10),
        _ => None,
    }
}
fn parse_token(token: &str) -> Option<Secret> {
    if token.len() != 2 * TOKEN {
        return None;
    }
    let mut bytes = Secret::new([0; TOKEN]);
    for (dst, pair) in bytes.iter_mut().zip(token.as_bytes().as_chunks::<2>().0) {
        *dst = hex_digit(pair[0])? << 4 | hex_digit(pair[1])?;
    }
    Some(bytes)
}

impl Links {
    #[cfg(test)]
    pub(crate) fn loopback_reader() -> (Self, String) {
        let mut links = Self {
            identity: Some(Identity::issue([]).unwrap()),
            entries: Vec::new(),
        };
        links.add("Temporary reader", true).unwrap();
        let token = links.entries[0]
            .token
            .iter()
            .map(|byte| format!("{byte:02x}"))
            .collect();
        (links, token)
    }
    #[cfg(test)]
    pub(crate) fn renew_loopback(&mut self) {
        self.identity = Some(Identity::issue([]).unwrap());
    }

    pub fn enabled(&self) -> bool {
        self.entries.iter().any(|e| e.enabled)
    }
    pub fn authorize(&self, token: &str) -> Option<Grant> {
        let key = parse_token(token)?;
        let mut grant = None;
        for (index, link) in self.entries.iter().enumerate() {
            if bool::from(link.token.as_slice().ct_eq(key.as_slice())) && link.enabled {
                grant = Some(Grant {
                    index: index as u32,
                    view_only: link.view_only,
                    name: link.name.clone(),
                    lease: link.lease.clone(),
                });
            }
        }
        grant
    }
    pub(crate) fn permits(&self, grant: &Grant) -> bool {
        self.entries.iter().any(|link| {
            link.enabled
                && link.view_only == grant.view_only
                && Arc::ptr_eq(&link.lease, &grant.lease)
        })
    }

    // A vault may be cloned, decoded again, or compacted by deleting an
    // unrelated row. Preserve only uninterrupted grants for the same token
    // and permission. A quick disable/enable still revokes the former lease.
    pub(crate) fn refreshed(&self, previous: &Self) -> Self {
        let mut next = self.clone();
        for entry in &mut next.entries {
            entry.lease = previous
                .entries
                .iter()
                .find(|old| {
                    entry.enabled
                        && old.enabled
                        && old.view_only == entry.view_only
                        && bool::from(old.token.as_slice().ct_eq(entry.token.as_slice()))
                })
                .map(|old| old.lease.clone())
                .unwrap_or_default();
        }
        next
    }
    pub(crate) fn certificate(&self) -> Option<&[u8]> {
        self.identity
            .as_ref()
            .map(|identity| identity.cert.as_slice())
    }
    pub fn tls_identity(&self) -> Option<(Vec<u8>, Vec<u8>)> {
        let id = self.identity.as_ref()?;
        Some((id.cert.clone(), id.key.to_vec()))
    }
    fn issue_token(&self) -> Option<Secret> {
        let mut key = Secret::new([0; TOKEN]);
        SystemRandom::new().fill(key.as_mut()).ok()?;
        (!self.entries.iter().any(|e| e.token == key)).then_some(key)
    }
    fn add(&mut self, name: &str, view_only: bool) -> Option<()> {
        let name = name.trim_matches(' ');
        if self.entries.len() >= LIMIT || !valid_name(name) {
            return None;
        }
        let token = self.issue_token()?;
        if self.identity.is_none() {
            self.identity = Some(Identity::current()?);
        }
        self.entries.push(Link {
            name: name.to_owned(),
            enabled: true,
            view_only,
            token,
            lease: Arc::default(),
        });
        Some(())
    }

    fn change(&mut self, index: usize, action: u32) -> Option<()> {
        if action == 5 && !self.entries.is_empty() {
            self.identity = Some(Identity::current()?);
            return Some(());
        }
        self.entries.get(index)?;
        match action {
            1 | 2 => self.entries[index].enabled = action == 1,
            3 => self.entries[index].token = self.issue_token()?,
            4 => {
                self.entries.remove(index);
                if self.entries.is_empty() {
                    self.identity = None;
                }
            }
            _ => return None,
        }
        Some(())
    }

    // Append only when links exist. A vault with no browser settings is
    // byte-for-byte compatible with older releases. The worst case still
    // fits the 8 KiB secret buffer with 32 full IPv6 device records.
    pub(crate) fn encode(&self, out: &mut Vec<u8>) {
        let Some(id) = &self.identity else { return };
        out.extend_from_slice(VERSION);
        out.push(self.entries.len() as u8);
        out.extend_from_slice(&(id.cert.len() as u16).to_be_bytes());
        out.extend_from_slice(&(id.key.len() as u16).to_be_bytes());
        out.extend_from_slice(&id.cert);
        out.extend_from_slice(&id.key);
        for entry in &self.entries {
            out.push(u8::from(entry.enabled) | (u8::from(entry.view_only) << 1));
            out.push(entry.name.len() as u8);
            out.extend_from_slice(entry.name.as_bytes());
            out.extend_from_slice(entry.token.as_slice());
        }
    }
    pub(crate) fn decode(mut data: &[u8]) -> Option<Self> {
        if data.is_empty() {
            return Some(Self::default());
        }
        let mut get = |n: usize| {
            let (v, rest) = data.split_at_checked(n)?;
            data = rest;
            Some(v)
        };
        if get(VERSION.len())? != VERSION {
            return None;
        }
        let count = get(1)?[0] as usize;
        let cert_len = u16::from_be_bytes(get(2)?.try_into().ok()?) as usize;
        let key_len = u16::from_be_bytes(get(2)?.try_into().ok()?) as usize;
        if !(1..=LIMIT).contains(&count) || cert_len > MAX_CERT || key_len > MAX_KEY {
            return None;
        }
        let cert = get(cert_len)?;
        let key = get(key_len)?;
        if !Identity::matches(cert, key) {
            return None;
        }
        let mut entries = Vec::<Link>::with_capacity(count);
        for _ in 0..count {
            let flags = get(1)?[0];
            let size = get(1)?[0] as usize;
            let name = std::str::from_utf8(get(size)?).ok()?;
            let token = Secret::new(get(TOKEN)?.try_into().ok()?);
            if flags > 3 || !valid_name(name) || entries.iter().any(|e| e.token == token) {
                return None;
            }
            entries.push(Link {
                name: name.to_owned(),
                enabled: flags & 1 != 0,
                view_only: flags & 2 != 0,
                token,
                lease: Arc::default(),
            });
        }
        if !data.is_empty() {
            return None;
        }
        Some(Self {
            entries,
            identity: Some(Identity {
                cert: cert.to_vec(),
                key: Zeroizing::new(key.to_vec()),
            }),
        })
    }
}

#[repr(C)]
pub struct WebInfo {
    name: [u8; 104],
    enabled: u32,
    view_only: u32,
}
impl Default for WebInfo {
    fn default() -> Self {
        Self {
            name: [0; 104],
            enabled: 0,
            view_only: 0,
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn ld_web_info(v: *const Vault, index: u32, out: *mut WebInfo) -> i32 {
    if out.is_null() {
        return 0;
    }
    let mut info = WebInfo::default();
    let Some(e) = v.as_ref().and_then(|v| v.web.entries.get(index as usize)) else {
        out.write(info);
        return 0;
    };
    info.name[..e.name.len()].copy_from_slice(e.name.as_bytes());
    info.enabled = u32::from(e.enabled);
    info.view_only = u32::from(e.view_only);
    out.write(info);
    1
}
#[no_mangle]
pub unsafe extern "C" fn ld_web_add(v: *mut Vault, name: *const c_char, view_only: u32) -> i32 {
    let Some(v) = v.as_mut() else { return 0 };
    if name.is_null() || view_only > 1 {
        return 0;
    }
    let Ok(name) = CStr::from_ptr(name).to_str() else {
        return 0;
    };
    i32::from(v.web.add(name, view_only != 0).is_some())
}
#[no_mangle]
pub unsafe extern "C" fn ld_web_change(v: *mut Vault, index: u32, action: u32) -> i32 {
    i32::from(
        v.as_mut()
            .and_then(|v| v.web.change(index as usize, action))
            .is_some(),
    )
}
// Never return a truncated capability or certificate fingerprint.
unsafe fn output(dst: *mut c_char, capacity: usize, bytes: &[u8]) -> usize {
    if dst.is_null() || capacity == 0 {
        return 0;
    }
    if bytes.is_empty() || capacity <= bytes.len() {
        dst.write(0);
        return 0;
    }
    std::ptr::copy_nonoverlapping(bytes.as_ptr(), dst.cast(), bytes.len());
    dst.add(bytes.len()).write(0);
    bytes.len()
}
#[no_mangle]
pub unsafe extern "C" fn ld_web_token(
    v: *const Vault,
    index: u32,
    dst: *mut c_char,
    capacity: usize,
) -> usize {
    let Some(e) = v.as_ref().and_then(|v| v.web.entries.get(index as usize)) else {
        return output(dst, capacity, &[]);
    };
    let mut buf = Zeroizing::new([0; TOKEN * 2]);
    const HEX: &[u8] = b"0123456789abcdef";
    for (byte, pair) in e.token.iter().zip(buf.as_chunks_mut::<2>().0) {
        pair[0] = HEX[(byte >> 4) as usize];
        pair[1] = HEX[(byte & 15) as usize];
    }
    output(dst, capacity, buf.as_slice())
}
#[no_mangle]
pub unsafe extern "C" fn ld_web_fingerprint(
    v: *const Vault,
    dst: *mut c_char,
    capacity: usize,
) -> usize {
    let Some(id) = v.as_ref().and_then(|v| v.web.identity.as_ref()) else {
        return output(dst, capacity, &[]);
    };
    let hash = digest(&SHA256, &id.cert);
    const HEX: &[u8] = b"0123456789ABCDEF";
    let mut buf = [b':'; 95];
    for (byte, group) in hash.as_ref().iter().zip(buf.chunks_mut(3)) {
        group[0] = HEX[(byte >> 4) as usize];
        group[1] = HEX[(byte & 15) as usize];
    }
    output(dst, capacity, buf.as_slice())
}

#[cfg(test)]
mod tests;
