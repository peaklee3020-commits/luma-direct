use super::*;
use crate::access::Device;
use rustls::{client::verify_server_name, pki_types::ServerName, server::ParsedCertificate};
use std::ffi::CString;

fn add(v: &mut Vault, name: &str, view_only: u32) -> bool {
    unsafe { ld_web_add(v, CString::new(name).unwrap().as_ptr(), view_only) == 1 }
}
fn token(v: &Vault, index: u32) -> Zeroizing<String> {
    let mut bytes = Zeroizing::new([0u8; 65]);
    assert_eq!(
        unsafe { ld_web_token(v, index, bytes.as_mut_ptr().cast(), bytes.len()) },
        64
    );
    assert_eq!(bytes[64], 0);
    Zeroizing::new(std::str::from_utf8(&bytes[..64]).unwrap().to_owned())
}
fn change(v: &mut Vault, index: u32, action: u32) -> bool {
    unsafe { ld_web_change(v, index, action) == 1 }
}

#[test]
fn legacy_password_and_device_vault_round_trips_and_links_remain_independent() {
    let mut v = Vault::default();
    assert_eq!(&v.encode()[..], b"LDV2\0\0");
    v.configure_personal("test fixture only").unwrap();
    v.add(Device::new("127.0.0.1:49812".parse().unwrap(), 1).unwrap())
        .unwrap();
    let previous = v.encode();
    let mut v = Vault::decode(&previous).unwrap();
    assert!(!v.web.enabled() && v.web.tls_identity().is_none());
    assert!(add(&mut v, "只读 设备", 1));
    let cap = token(&v, 0);
    let mut migrated = Vault::decode(&v.encode()).unwrap();
    assert!(migrated.web.authorize(&cap).unwrap().view_only);
    assert!(migrated.personal() && migrated.devices.len() == 1);
    assert!(change(&mut v, 0, 4));
    assert!(v.web.tls_identity().is_none() && v.encode() == previous);
    migrated
        .configure(true, false, "replacement fixture")
        .unwrap();
    migrated.configure(false, false, "").unwrap();
    let only_web = Vault::decode(&migrated.encode()).unwrap();
    assert!(
        !only_web.enabled()
            && only_web.devices.is_empty()
            && only_web.web.authorize(&cap).is_some()
    );
}

#[test]
fn permissions_rotation_revocation_and_certificate_reissue_are_distinct() {
    let mut v = Vault::default();
    assert!(add(&mut v, "控制台", 0) && add(&mut v, "只读", 1));
    let master = token(&v, 0);
    let observer = token(&v, 1);
    let before = v.web.tls_identity().unwrap();
    let grant = v.web.authorize(&master).unwrap();
    assert!(!grant.view_only && grant.index == 0 && grant.name == "控制台");
    assert!(v.web.authorize(&observer).unwrap().view_only);
    assert!(v.web.authorize(&master[..63]).is_none());
    assert!(v.web.authorize(&format!("{}0", *master)).is_none());
    assert!(v.web.authorize(&"A".repeat(64)).is_none());
    assert!(change(&mut v, 0, 2) && v.web.authorize(&master).is_none() && v.web.enabled());
    assert!(change(&mut v, 1, 2) && !v.web.enabled());
    let mut v = Vault::decode(&v.encode()).unwrap();
    assert!(!v.web.enabled() && v.web.authorize(&observer).is_none());
    assert!(change(&mut v, 0, 3) && !v.web.enabled());
    let rotated = token(&v, 0);
    assert!(
        change(&mut v, 0, 1)
            && v.web.authorize(&rotated).is_some()
            && v.web.authorize(&master).is_none()
    );
    assert!(change(&mut v, 0, 5));
    let after = v.web.tls_identity().unwrap();
    assert!(before.0 != after.0 && before.1 != after.1 && v.web.authorize(&rotated).is_some());
    assert!(change(&mut v, 0, 4) && v.web.authorize(&rotated).is_none());
    assert!(change(&mut v, 0, 1) && v.web.authorize(&observer).unwrap().view_only);
    assert!(!change(&mut v, 1, 4) && !change(&mut v, 0, 99));
    assert!(change(&mut v, 0, 4) && v.encode().as_slice() == b"LDV2\0\0");
    assert!(!change(&mut v, 0, 5));
}

#[test]
fn certificate_has_ip_sans_and_a_matching_private_key() {
    let names = ["10.0.0.7", "100.75.9.8", "fd00::1234"];
    let identity = Identity::issue(names.map(|name| name.parse().unwrap())).unwrap();
    let cert = CertificateDer::from(identity.cert.as_slice());
    let parsed = ParsedCertificate::try_from(&cert).unwrap();
    for name in names.into_iter().chain(["localhost", "127.0.0.1", "::1"]) {
        verify_server_name(&parsed, &ServerName::try_from(name).unwrap()).unwrap();
    }
    assert!(verify_server_name(&parsed, &ServerName::try_from("192.0.2.1").unwrap()).is_err());
    assert!(Identity::matches(&identity.cert, &identity.key));
    let other = Identity::issue([]).unwrap();
    assert!(!Identity::matches(&identity.cert, &other.key));
}

#[test]
fn native_interface_rejects_bad_names_and_never_partially_returns_a_secret() {
    let mut v = Vault::default();
    for name in [
        "",
        "  ",
        "line\nbreak",
        "\nleading",
        "trailing\t",
        "文\u{2028}",
        "\u{202e}abc",
        "\u{200b}",
        "x\u{7f}",
        &"x".repeat(104),
    ] {
        assert!(!add(&mut v, name, 0));
    }
    assert!(!add(&mut v, "x", 2) && v.web.tls_identity().is_none());
    assert!(add(&mut v, " 显示器 A ", 1));
    let mut info = WebInfo::default();
    assert_eq!(unsafe { ld_web_info(&v, 0, &mut info) }, 1);
    assert_eq!(info.view_only, 1);
    assert_eq!(info.enabled, 1);
    assert_eq!(
        std::str::from_utf8(&info.name)
            .unwrap()
            .trim_end_matches('\0'),
        "显示器 A"
    );
    let mut b = [42u8; 96];
    assert_eq!(unsafe { ld_web_token(&v, 0, b.as_mut_ptr().cast(), 64) }, 0);
    assert!(b[0] == 0 && b[1..].iter().all(|c| *c == 42));
    assert_eq!(
        unsafe { ld_web_fingerprint(&v, b.as_mut_ptr().cast(), 96) },
        95
    );
    assert_eq!(b[95], 0);
    assert_eq!(b.iter().filter(|c| **c == b':').count(), 31);
    assert_eq!(unsafe { ld_web_info(&v, 1, &mut info) }, 0);
    assert!(info.enabled == 0 && info.name[0] == 0);
}

#[test]
fn maximum_vault_and_malformed_extension_are_bounded() {
    let mut v = Vault::default();
    v.configure(true, false, "fixture only").unwrap();
    for i in 0..32 {
        let addr = format!(
            "[fdfe:1234:aaaa:2222:bbbb:3333:cccc:4444%4294967295]:{}",
            50321 + i
        );
        let mut d = Device::new(addr.parse().unwrap(), 1).unwrap();
        d.inbound = i < 16;
        v.add(d).unwrap();
    }
    let old_len = v.encode().len();
    for i in 0..8 {
        assert!(add(
            &mut v,
            &format!("{i}{}", "文".repeat(34)),
            (i & 1) as u32
        ));
    }
    assert!(!add(&mut v, "ninth", 0));
    let data = v.encode();
    assert!(data.len() <= crate::access::MAX_BLOB && Vault::decode(&data).is_some());
    for n in [old_len + 1, old_len + 5, data.len() / 2, data.len() - 1] {
        assert!(Vault::decode(&data[..n]).is_none());
    }
    let mut extra = data.clone();
    extra.push(0);
    assert!(Vault::decode(&extra).is_none());
    let mut unknown = data.clone();
    unknown[old_len] ^= 1;
    assert!(Vault::decode(&unknown).is_none());
}
