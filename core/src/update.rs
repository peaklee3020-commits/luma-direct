//! Parse only the stable channel of our own repository. Signed manifests bind a
//! platform and version to exact installer bytes, independently of HTTPS.
use ring::{digest, signature};
use serde_json::Value;

#[cfg(test)]
mod tests;

const MAX_METADATA: usize = 512 * 1024;
const MAX_MANIFEST: usize = 16384;
const MAX_INSTALLER: u64 = 128 * 1024 * 1024;
const CURRENT: &str = env!("CARGO_PKG_VERSION");

#[derive(Debug, PartialEq)]
#[repr(i32)]
enum Error {
    Invalid = -1,
    Unsigned = -2,
}

type Hash = [u8; 32];

fn hex(value: &str) -> Result<Hash, Error> {
    if value.len() != 64 || !value.bytes().all(|c| c.is_ascii_hexdigit()) {
        return Err(Error::Invalid);
    }
    let mut bytes = [0; 32];
    for (i, byte) in bytes.iter_mut().enumerate() {
        *byte = u8::from_str_radix(&value[i * 2..i * 2 + 2], 16).map_err(|_| Error::Invalid)?;
    }
    Ok(bytes)
}

fn public_key() -> Result<Hash, Error> {
    hex(include_str!("../../packaging/update-key.txt").trim())
}

fn version(value: &str) -> Result<[u32; 3], Error> {
    let mut numbers = [0; 3];
    let mut parts = value.split('.');
    for number in &mut numbers {
        let part = parts.next().ok_or(Error::Invalid)?;
        *number = part.parse().map_err(|_| Error::Invalid)?;
        if number.to_string() != part {
            return Err(Error::Invalid);
        }
    }
    if parts.next().is_some() {
        return Err(Error::Invalid);
    }
    Ok(numbers)
}

#[derive(Debug)]
struct Package {
    version: String,
    asset: String,
    size: u64,
}

fn installer(tag: &str, platform: u32) -> Result<String, Error> {
    let suffix = match platform {
        1 => "macOS-Universal.dmg",
        2 => "Windows-x64-Setup.exe",
        _ => return Err(Error::Invalid),
    };
    Ok(format!("Luma-Direct-{tag}-{suffix}"))
}

fn latest(data: &[u8], platform: u32, current: &str) -> Result<Option<Package>, Error> {
    if data.len() > MAX_METADATA {
        return Err(Error::Invalid);
    }
    let meta: Value = serde_json::from_slice(data).map_err(|_| Error::Invalid)?;
    if meta["draft"] != false || meta["prerelease"] != false {
        return Err(Error::Invalid);
    }
    let tag = meta["tag_name"]
        .as_str()
        .and_then(|s| s.strip_prefix('v'))
        .ok_or(Error::Invalid)?;
    if version(tag)? <= version(current)? {
        return Ok(None);
    }
    let assets = meta["assets"].as_array().ok_or(Error::Invalid)?;
    let size_of = |name: &str, max: u64| {
        let mut entries = assets.iter().filter(|a| a["name"] == name);
        let found = entries.next().ok_or(Error::Unsigned)?;
        if entries.next().is_some() || found["state"] != "uploaded" {
            return Err(Error::Invalid);
        }
        found["size"]
            .as_u64()
            .filter(|s| (1..=max).contains(s))
            .ok_or(Error::Invalid)
    };
    let asset = installer(tag, platform)?;
    let size = size_of(&asset, MAX_INSTALLER)?;
    size_of(&format!("SHA256SUMS-{tag}.txt"), MAX_MANIFEST as u64)?;
    if size_of(&format!("SHA256SUMS-{tag}.txt.sig"), 64)? != 64 {
        return Err(Error::Invalid);
    }
    Ok(Some(Package {
        version: tag.to_owned(),
        asset,
        size,
    }))
}

fn approved_hash(key: &[u8], manifest: &[u8], sig: &[u8], asset: &str) -> Result<Hash, Error> {
    if manifest.len() > MAX_MANIFEST {
        return Err(Error::Invalid);
    }
    signature::UnparsedPublicKey::new(&signature::ED25519, key)
        .verify(manifest, sig)
        .map_err(|_| Error::Unsigned)?;
    let mut found = None;
    for line in std::str::from_utf8(manifest)
        .map_err(|_| Error::Invalid)?
        .lines()
    {
        let (hash, name) = line.split_once("  ").ok_or(Error::Invalid)?;
        if name.is_empty()
            || !name
                .bytes()
                .all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c))
        {
            return Err(Error::Invalid);
        }
        let hash = hex(hash)?;
        if asset == name && found.replace(hash).is_some() {
            return Err(Error::Invalid);
        }
    }
    found.ok_or(Error::Invalid)
}

fn matches_hash(data: &[u8], expected: &Hash) -> bool {
    digest::digest(&digest::SHA256, data).as_ref() == expected
}

#[repr(C)]
pub struct UpdateInfo {
    size: u64,
    version: [u8; 40],
    asset: [u8; 96],
}

// SAFETY: all exported functions are synchronous, never retain caller data,
// and require valid buffers of the stated length from the native UI.
#[no_mangle]
pub unsafe extern "C" fn ld_update_latest(
    data: *const u8,
    len: usize,
    platform: u32,
    result: *mut UpdateInfo,
) -> i32 {
    if data.is_null() || result.is_null() || len > MAX_METADATA {
        return Error::Invalid as i32;
    }
    match latest(std::slice::from_raw_parts(data, len), platform, CURRENT) {
        Ok(Some(p)) => {
            let mut out = UpdateInfo {
                size: p.size,
                version: [0; 40],
                asset: [0; 96],
            };
            // A strict version is at most 3 x 10 digits and two dots.
            out.version[..p.version.len()].copy_from_slice(p.version.as_bytes());
            out.asset[..p.asset.len()].copy_from_slice(p.asset.as_bytes());
            result.write(out);
            1
        }
        Ok(None) => 0,
        Err(e) => e as i32,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ld_update_manifest(
    info: *const UpdateInfo,
    platform: u32,
    manifest: *const u8,
    len: usize,
    sig: *const u8,
    sig_len: usize,
    output: *mut u8,
) -> bool {
    if info.is_null()
        || manifest.is_null()
        || sig.is_null()
        || output.is_null()
        || len > MAX_MANIFEST
        || sig_len != 64
    {
        return false;
    }
    let parse = || {
        let name = &(*info).version;
        let tag = std::ffi::CStr::from_bytes_until_nul(name)
            .ok()?
            .to_str()
            .ok()?;
        if version(tag).ok()? <= version(CURRENT).ok()? {
            return None;
        }
        let expected = installer(tag, platform).ok()?;
        approved_hash(
            &public_key().ok()?,
            std::slice::from_raw_parts(manifest, len),
            std::slice::from_raw_parts(sig, sig_len),
            &expected,
        )
        .ok()
    };
    if let Some(hash) = parse() {
        std::ptr::copy_nonoverlapping(hash.as_ptr(), output, hash.len());
        return true;
    }
    false
}

#[no_mangle]
pub unsafe extern "C" fn ld_update_digest(
    data: *const u8,
    len: usize,
    expected: *const Hash,
) -> bool {
    !data.is_null()
        && !expected.is_null()
        && (1..=MAX_INSTALLER as usize).contains(&len)
        && matches_hash(std::slice::from_raw_parts(data, len), &*expected)
}
