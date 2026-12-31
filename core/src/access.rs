//! Local access policy. Secrets are only serialized for the native OS vault.
//! Only the UI publishes committed snapshots. Workers never persist them.
mod live;
use crate::{
    auth,
    net::{self, Wire},
    protocol::send,
};
use anyhow::{anyhow, ensure, Result};
use argon2::{Algorithm, Argon2, Params, Version};
pub(crate) use live::HostAccess;
use ring::rand::{SecureRandom, SystemRandom};
use std::net::SocketAddr;
use tokio::io::AsyncReadExt;
use zeroize::{Zeroize, Zeroizing};

pub const PIN: u8 = 0;
pub const PASSWORD: u8 = 1;
pub const TRUSTED: u8 = 2;
pub const REQUEST: u8 = 4;
const LIMIT: usize = 16;
const PASSWORD_REQUEST: u8 = PASSWORD | REQUEST;
const HEADER: usize = 17;
pub const MAX_BLOB: usize = 8192;

fn random<const N: usize>() -> Result<[u8; N]> {
    let mut x = [0; N];
    SystemRandom::new()
        .fill(&mut x)
        .map_err(|_| anyhow!("系统随机数不可用"))?;
    Ok(x)
}
fn derive(password: &str, salt: &[u8; 16]) -> Result<Zeroizing<[u8; 32]>> {
    ensure!(valid_password(password), "请使用 6 到 128 个字符的固定密码");
    let mut key = Zeroizing::new([0; 32]);
    let params = Params::new(19 * 1024, 2, 1, Some(32)).map_err(|_| anyhow!("密码参数错误"))?;
    Argon2::new(Algorithm::Argon2id, Version::V0x13, params)
        .hash_password_into(password.as_bytes(), salt, key.as_mut())
        .map_err(|_| anyhow!("密码处理失败"))?;
    Ok(key)
}
pub fn valid_password(s: &str) -> bool {
    (6..=128).contains(&s.chars().count())
        && !s.trim().is_empty()
        && !s.chars().any(char::is_control)
}

// Stored only in the host's OS vault. No peer-supplied flag can enable this mode.
#[derive(Clone, Copy, PartialEq, Eq)]
enum AccessMode {
    Password = 1,
    Confirm = 2,
    Personal = 3,
}

#[derive(Clone, PartialEq, Eq)]
struct Fixed {
    salt: [u8; 16],
    key: Zeroizing<[u8; 32]>,
    access: AccessMode,
}
#[derive(Clone, PartialEq, Eq)]
pub struct Device {
    pub(crate) inbound: bool,
    platform: u8,
    pub(crate) peer: SocketAddr,
    id: [u8; 16],
    pub(crate) key: Zeroizing<[u8; 32]>,
}
impl Device {
    pub fn label(&self) -> String {
        let role = if self.inbound {
            "可访问本机"
        } else {
            "我可访问"
        };
        let system = if self.platform == 1 { "Mac" } else { "Windows" };
        let stamp = u32::from_be_bytes(self.id[..4].try_into().unwrap());
        let address = if self.inbound || self.peer.port() == net::PORT {
            self.peer.ip().to_string()
        } else {
            self.peer.to_string()
        };
        format!("{role} · {system} · {address} · {stamp:08X}")
    }
    pub fn new(peer: SocketAddr, platform: u32) -> Result<Self> {
        Ok(Self {
            inbound: true,
            peer,
            platform: platform as u8,
            id: random()?,
            key: Zeroizing::new(random()?),
        })
    }
    pub async fn issue(&self, wire: &mut Wire) -> Result<()> {
        let mut bytes = Zeroizing::new([0; 48]);
        bytes[..16].copy_from_slice(&self.id);
        bytes[16..].copy_from_slice(self.key.as_ref());
        send(&mut wire.tx, bytes.as_ref()).await
    }
    pub async fn receive(wire: &mut Wire, peer: SocketAddr, platform: u32) -> Result<Self> {
        let mut id = [0; 16];
        let mut key = Zeroizing::new([0; 32]);
        wire.rx.read_exact(&mut id).await?;
        wire.rx.read_exact(key.as_mut()).await?;
        Ok(Self {
            inbound: false,
            peer,
            platform: platform as u8,
            id,
            key,
        })
    }
}

#[derive(Default, Clone)]
pub struct Vault {
    fixed: Option<Fixed>,
    pub devices: Vec<Device>,
    pub web: crate::browser::links::Links,
}
impl Vault {
    pub fn enabled(&self) -> bool {
        self.fixed.is_some()
    }
    pub fn confirm(&self) -> bool {
        self.fixed
            .as_ref()
            .is_none_or(|f| f.access == AccessMode::Confirm)
    }
    pub fn personal(&self) -> bool {
        self.fixed
            .as_ref()
            .is_some_and(|f| f.access == AccessMode::Personal)
    }
    pub fn configure(&mut self, on: bool, confirm: bool, password: &str) -> Result<()> {
        self.configure_mode(
            on,
            if confirm {
                AccessMode::Confirm
            } else {
                AccessMode::Password
            },
            password,
        )
    }
    pub fn configure_personal(&mut self, password: &str) -> Result<()> {
        self.configure_mode(true, AccessMode::Personal, password)
    }
    fn configure_mode(&mut self, on: bool, access: AccessMode, password: &str) -> Result<()> {
        if !on {
            self.fixed = None;
        } else if password.is_empty() {
            let current = self
                .fixed
                .as_mut()
                .ok_or_else(|| anyhow!("请先设置固定密码"))?;
            current.access = access;
            return Ok(());
        } else {
            let salt = random()?;
            let key = derive(password, &salt)?;
            self.fixed = Some(Fixed { salt, key, access });
        }
        // Password changes invalidate native host-issued device tokens.
        // Explicitly managed browser links have their own revocation policy.
        self.devices.retain(|d| !d.inbound);
        Ok(())
    }
    pub fn room(&self, inbound: bool) -> bool {
        self.devices.iter().filter(|d| d.inbound == inbound).count() < LIMIT
    }
    pub fn add(&mut self, device: Device) -> Result<()> {
        ensure!(!device.inbound || self.enabled(), "无人值守已关闭");
        if !device.inbound {
            self.devices.retain(|d| d.inbound || d.peer != device.peer);
        }
        ensure!(self.room(device.inbound), "设备已满，请先移除旧设备");
        self.devices.push(device);
        Ok(())
    }
    pub fn trusted_system(&self, index: usize) -> u32 {
        self.devices
            .iter()
            .rev()
            .filter(|d| !d.inbound)
            .nth(index)
            .map_or(0, |d| u32::from(d.platform))
    }
    pub fn trusted_endpoint(&self, index: usize) -> Option<String> {
        let peer = self
            .devices
            .iter()
            .rev()
            .filter(|d| !d.inbound)
            .nth(index)?
            .peer;
        Some(if peer.port() == net::PORT {
            peer.ip().to_string()
        } else {
            peer.to_string()
        })
    }
    fn outgoing(&self, target: SocketAddr) -> Option<&Device> {
        self.devices.iter().find(|d| !d.inbound && d.peer == target)
    }
    pub fn encode(&self) -> Zeroizing<Vec<u8>> {
        let mut b = Zeroizing::new(Vec::with_capacity(MAX_BLOB));
        b.extend_from_slice(b"LDV2");
        if let Some(f) = &self.fixed {
            b.push(f.access as u8);
            b.extend_from_slice(&f.salt);
            b.extend_from_slice(f.key.as_ref());
        } else {
            b.push(0);
        }
        b.push(self.devices.len() as u8);
        for d in &self.devices {
            let peer = d.peer.to_string();
            b.extend_from_slice(&[u8::from(d.inbound), d.platform, peer.len() as u8]);
            b.extend_from_slice(peer.as_bytes());
            b.extend_from_slice(&d.id);
            b.extend_from_slice(d.key.as_ref());
        }
        self.web.encode(&mut b);
        b
    }
    pub fn decode(mut b: &[u8]) -> Option<Self> {
        fn get<'a>(b: &mut &'a [u8], n: usize) -> Option<&'a [u8]> {
            let (head, tail) = b.split_at_checked(n)?;
            *b = tail;
            Some(head)
        }
        if b.is_empty() {
            return Some(Self::default());
        }
        if b.len() > MAX_BLOB || get(&mut b, 4)? != b"LDV2" {
            return None;
        }
        let flags = get(&mut b, 1)?[0];
        let fixed = if flags == 0 {
            None
        } else {
            Some(Fixed {
                salt: get(&mut b, 16)?.try_into().ok()?,
                key: Zeroizing::new(get(&mut b, 32)?.try_into().ok()?),
                access: match flags {
                    1 => AccessMode::Password,
                    2 => AccessMode::Confirm,
                    3 => AccessMode::Personal,
                    _ => return None,
                },
            })
        };
        let mut v = Self {
            fixed,
            devices: vec![],
            web: Default::default(),
        };
        let count = get(&mut b, 1)?[0];
        for _ in 0..count {
            let h = get(&mut b, 3)?;
            if h[0] > 1 || !(1..=2).contains(&h[1]) {
                return None;
            }
            let peer = net::parse(std::str::from_utf8(get(&mut b, h[2] as usize)?).ok()?).ok()?;
            v.add(Device {
                inbound: h[0] == 1,
                platform: h[1],
                peer,
                id: get(&mut b, 16)?.try_into().ok()?,
                key: Zeroizing::new(get(&mut b, 32)?.try_into().ok()?),
            })
            .ok()?;
        }
        if v.devices.len() != count as usize {
            return None;
        }
        v.web = crate::browser::links::Links::decode(b)?;
        Some(v)
    }
}

#[derive(Default, Clone)]
pub struct Policy {
    pub vault: Vault,
    pub login: u8,
}
pub struct Check {
    pub manual: bool,
    pub enroll: bool,
    method: u8,
    id: [u8; 16],
}
impl Policy {
    pub fn valid(&self, host: bool, credential: &str) -> bool {
        if host && self.login != PIN {
            return false;
        }
        match self.login {
            PIN | REQUEST => {
                credential.len() == 8 && credential.bytes().all(|b| b.is_ascii_digit())
            }
            PASSWORD | PASSWORD_REQUEST => valid_password(credential),
            TRUSTED => credential.is_empty(),
            _ => false,
        }
    }
    pub async fn authenticate_host(&self, wire: &mut Wire, pin: &str) -> Result<Check> {
        let mut header = [0u8; HEADER];
        wire.rx.read_exact(&mut header).await?;
        let method = header[0] & !REQUEST;
        ensure!(
            method <= TRUSTED && header[0] != (TRUSTED | REQUEST),
            "无效登录方式"
        );
        let requested = header[0] & REQUEST != 0;
        let mut salt = random::<16>()?;
        let mut dummy = Zeroizing::new(random::<32>()?);
        let credential: &[u8] = match method {
            PIN => pin.as_bytes(),
            PASSWORD => {
                if let Some(f) = &self.vault.fixed {
                    salt = f.salt;
                    f.key.as_ref()
                } else {
                    dummy.as_ref()
                }
            }
            _ => self
                .vault
                .devices
                .iter()
                .find(|d| d.inbound && self.vault.enabled() && d.id == header[1..])
                .map(|d| d.key.as_slice())
                .unwrap_or(dummy.as_ref()),
        };
        send(&mut wire.tx, &salt).await?;
        let context = [wire.binding.as_slice(), &header, &salt].concat();
        auth::pair(&mut wire.rx, &mut wire.tx, true, credential, &context).await?;
        dummy.zeroize();
        let enroll = requested && self.vault.enabled() && self.vault.room(true);
        Ok(Check {
            method,
            id: header[1..].try_into().unwrap(),
            manual: !self.vault.personal()
                && (method == PIN || (method == PASSWORD && self.vault.confirm()) || requested),
            enroll,
        })
    }
    pub async fn authenticate_client(
        &self,
        wire: &mut Wire,
        target: SocketAddr,
        credential: &str,
    ) -> Result<()> {
        ensure!(self.valid(false, credential), "请检查输入的配对码或密码");
        let mut header = [0u8; HEADER];
        header[0] = self.login;
        let mode = self.login & !REQUEST;
        let device = if mode == TRUSTED {
            let d = self
                .vault
                .outgoing(target)
                .ok_or_else(|| anyhow!("此地址没有信任记录，请先请求信任"))?;
            header[1..].copy_from_slice(&d.id);
            Some(d)
        } else {
            None
        };
        send(&mut wire.tx, &header).await?;
        let mut salt = [0u8; 16];
        wire.rx.read_exact(&mut salt).await?;
        let context = [wire.binding.as_slice(), &header, &salt].concat();
        let derived;
        let secret: &[u8] = if mode == PASSWORD {
            derived = derive(credential, &salt)?;
            derived.as_ref()
        } else if let Some(d) = device {
            d.key.as_ref()
        } else {
            credential.as_bytes()
        };
        auth::pair(&mut wire.rx, &mut wire.tx, false, secret, &context).await
    }
    pub fn known(&self, target: SocketAddr) -> bool {
        self.vault.outgoing(target).is_some()
    }
}

#[cfg(test)]
#[test]
fn password_length_and_rotating_code_are_independent() {
    for sample in ["642903", "abcdef", "69a3bZ", "原来的复杂密语仍然可用"] {
        assert!(valid_password(sample));
    }
    assert!(valid_password(&"z".repeat(128)));
    for sample in ["abcde", "01234", "      ", "abcdef\n", &"x".repeat(129)] {
        assert!(!valid_password(sample));
    }
    let mut user = Vault::default();
    assert!(user.configure_personal("652870").is_ok());
    assert!(user.personal());
    let policy = Policy::default();
    assert!(!policy.valid(false, "652870"));
    assert!(policy.valid(false, "65287042"));
}
