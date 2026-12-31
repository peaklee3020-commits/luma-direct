#!/usr/bin/env node
// Offline release signing. The private key is never part of the repository, app or CI.
import { createHash, createPrivateKey, createPublicKey, generateKeyPairSync, sign, verify } from "node:crypto";
import { existsSync, lstatSync, mkdirSync, readFileSync, realpathSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { basename, dirname, join, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";
import { strict as assert } from "node:assert";

const root = realpathSync(fileURLToPath(new URL("../", import.meta.url)));
const pinned = join(root, "packaging", "update-key.txt");
const publisher = resolve(process.env.LUMA_PUBLISHER || join(homedir(), ".config", "luma-direct-publisher"));
const keyFile = join(publisher, "updates-ed25519.pem");
const [command, file] = process.argv.slice(2);
function protect(path, directory = false) {
    const stat = lstatSync(path);
    assert(directory ? stat.isDirectory() : stat.isFile(), "Expected a private local file or directory");
    assert(process.getuid && stat.uid === process.getuid() && (stat.mode & 0o077) === 0,
        "Use an owner-only publisher directory (0700) and signing key (0600)");
    assert(!(realpathSync(path) + sep).startsWith(root + sep), "Keep signing keys outside the source tree");
}
function publicKey() {
    const hex = readFileSync(pinned, "utf8").trim();
    assert.match(hex, /^[0-9a-f]{64}$/);
    return createPublicKey({ key: { kty: "OKP", crv: "Ed25519", x: Buffer.from(hex, "hex").toString("base64url") }, format: "jwk" });
}
function checkManifest() {
    const version = readFileSync(join(root,"Cargo.toml"),"utf8").match(/^version = "([0-9.]+)"$/m)[1];
    assert.equal(basename(file), "SHA256SUMS-" + version + ".txt");
    const bytes = readFileSync(file);
    assert(bytes.length > 0 && bytes.length <= 16384);
    const expected = new Set(["macOS-Universal.dmg", "Windows-x64-Setup.exe", "Windows-x64-Display-Setup.exe",
        "Display-Check-Windows-x64.zip", "Quality.html", "Source.tar.gz"].map(s => "Luma-Direct-" + version + "-" + s));
    for (const line of bytes.toString("utf8").trimEnd().split("\n")) {
        const match = /^([a-f0-9]{64})  ([A-Za-z0-9._-]+)$/.exec(line);
        assert(match && expected.delete(match[2]), "Unexpected or duplicate release file");
        const path = join(dirname(file), match[2]);
        assert(lstatSync(path).isFile());
        assert.equal(createHash("sha256").update(readFileSync(path)).digest("hex"), match[1], "Artifact changed");
    }
    assert.equal(expected.size, 0, "Incomplete release");
    return bytes;
}
if (command === "init" && !file) {
    assert(!existsSync(pinned), "A public key is already pinned. Restore the publisher backup instead of rotating it.");
    process.umask(0o077);
    mkdirSync(publisher, { recursive: true, mode: 0o700 });
    protect(publisher, true);
    // Never overwrite either side of the key pair by accident.
    const { publicKey, privateKey } = generateKeyPairSync("ed25519");
    const hex = Buffer.from(publicKey.export({ format:"jwk" }).x, "base64url").toString("hex");
    writeFileSync(keyFile, privateKey.export({ type:"pkcs8", format:"pem" }), { flag:"wx", mode:0o600 });
    process.umask(0o022);
    writeFileSync(pinned, hex + "\n", { flag:"wx", mode:0o644 });
    console.log("Update key created. Back up the private publisher directory securely.");
} else if ((command === "sign" || command === "verify") && file) {
    const key = publicKey();
    const bytes = checkManifest();
    if (command === "sign") {
        protect(publisher, true);
        protect(keyFile);
        const signature = sign(null, bytes, createPrivateKey(readFileSync(keyFile)));
        assert(verify(null, bytes, key, signature), "Wrong publishing key");
        writeFileSync(file + ".sig", signature, { flag:"wx" });
    }
    assert(verify(null, bytes, key, readFileSync(file + ".sig")), "Invalid update signature");
    console.log("Verified Ed25519 release signature and all six artifacts");
} else {
    throw Error("Usage: node scripts/update-sign.mjs init | sign PATH/TO/SHA256SUMS-VERSION.txt | verify PATH/TO/SHA256SUMS-VERSION.txt");
}
