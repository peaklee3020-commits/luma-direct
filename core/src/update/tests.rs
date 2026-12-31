use super::*;
use ring::{
    rand::SystemRandom,
    signature::{Ed25519KeyPair, KeyPair},
};
use serde_json::{json, Value};

fn metadata() -> Value {
    json!({"tag_name":"v0.10.0","draft":false,"prerelease":false,
    "assets":[
        {"name":"Luma-Direct-0.10.0-Windows-x64-Setup.exe","size":6543210,"state":"uploaded",
         "browser_download_url":"https://unrelated.invalid/do-not-use"},
        {"name":"Luma-Direct-0.10.0-macOS-Universal.dmg","size":7654321,"state":"uploaded"},
        {"name":"SHA256SUMS-0.10.0.txt","size":620,"state":"uploaded"},
        {"name":"SHA256SUMS-0.10.0.txt.sig","size":64,"state":"uploaded"}
    ]})
}

fn check(data: &Value, platform: u32) -> Result<Option<Package>, Error> {
    latest(&serde_json::to_vec(data).unwrap(), platform, "0.9.17")
}

#[test]
fn versions_are_numeric_and_only_strict_release_tags_are_accepted() {
    let mut meta = metadata();
    for version in ["v0.9.17", "v0.9.8", "v0.0.0"] {
        meta["tag_name"] = json!(version);
        assert!(check(&meta, 1).unwrap().is_none());
    }
    for version in [
        "v0.9.18-beta",
        "0.9.18",
        "v999999999999999.0.0",
        "v/ab",
        "v0.10",
        "v0.10.01",
        "v0.10.0?foo",
        "v0.10.0\n",
        "v0.10.+1",
        "v0.10.0.1",
        "v0.10.0/../../bad",
    ] {
        meta["tag_name"] = json!(version);
        assert!(check(&meta, 1).is_err(), "{version}");
    }
    for flag in ["draft", "prerelease"] {
        let mut meta = metadata();
        meta[flag] = json!(true);
        assert!(check(&meta, 2).is_err());
    }
}

#[test]
fn platform_and_release_paths_are_derived_locally() {
    let win = check(&metadata(), 2).unwrap().unwrap();
    assert_eq!(win.version, "0.10.0");
    assert_eq!(win.asset, "Luma-Direct-0.10.0-Windows-x64-Setup.exe");
    assert_eq!(win.size, 6543210);
    let mac = check(&metadata(), 1).unwrap().unwrap();
    assert_eq!(mac.asset, "Luma-Direct-0.10.0-macOS-Universal.dmg");
    assert_eq!(mac.size, 7654321);
    assert!(check(&metadata(), 3).is_err());
    assert!(latest(b"not json", 1, "0.0.1").is_err());
    for (index, field, value) in [
        (
            0,
            "name",
            json!("Luma-Direct-0.10.0-Windows-x64-Display-Setup.exe"),
        ),
        (0, "state", json!("new")),
        (0, "size", json!(0)),
        (0, "size", json!(512 * 1024 * 1024)),
        (2, "size", json!(1024 * 1024)),
        (3, "size", json!(63)),
    ] {
        let mut meta = metadata();
        meta["assets"][index][field] = value;
        assert!(check(&meta, 2).is_err());
    }
    let mut meta = metadata();
    meta["assets"][2] = meta["assets"][0].clone();
    assert!(check(&meta, 2).is_err());
    let mut meta = metadata();
    meta["assets"].as_array_mut().unwrap().pop();
    assert_eq!(check(&meta, 2).unwrap_err(), Error::Unsigned);
    // v0.4.16 and older have no signature. They must still be recognized as old.
    assert!(latest(&serde_json::to_vec(&meta).unwrap(), 2, "0.10.0")
        .unwrap()
        .is_none());
}

fn key() -> Ed25519KeyPair {
    let der = Ed25519KeyPair::generate_pkcs8(&SystemRandom::new()).unwrap();
    Ed25519KeyPair::from_pkcs8(der.as_ref()).unwrap()
}

#[test]
fn require_signature_over_exact_checksums_and_one_correct_package() {
    let key_a = key();
    let key_b = key();
    let pk = key_a.public_key().as_ref();
    let asset = "Luma-Direct-0.10.0-macOS-Universal.dmg";
    let hash = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    let good = format!("{hash}  {asset}\n{hash}  Luma-Direct-0.10.0-Source.tar.gz\n");
    let data = good.as_bytes();
    let sig = key_a.sign(data);
    let digest = approved_hash(pk, data, sig.as_ref(), asset).unwrap();
    assert!(matches_hash(b"abc", &digest));
    assert!(!matches_hash(b"abd", &digest));
    assert!(approved_hash(key_b.public_key().as_ref(), data, sig.as_ref(), asset).is_err());
    assert!(approved_hash(pk, &data[1..], sig.as_ref(), asset).is_err());
    assert!(approved_hash(
        pk,
        data,
        sig.as_ref(),
        "Luma-Direct-0.10.1-macOS-Universal.dmg"
    )
    .is_err());
    for broken in [
        format!("{good}{good}"),
        format!("x{hash}  {asset}\n"),
        format!("{hash}  ../{asset}\n"),
        format!("{hash} {asset}"),
        format!("{hash}  {asset}\nmalformed\n"),
    ] {
        let data = broken.as_bytes();
        assert!(approved_hash(pk, data, key_a.sign(data).as_ref(), asset).is_err());
    }
}

#[test]
fn embedded_release_public_key_is_valid() {
    assert_ne!(public_key().unwrap(), [0; 32]);
}
