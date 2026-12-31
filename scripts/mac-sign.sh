#!/bin/bash
# Use a dedicated, untrusted local code-signing identity, or an installed Developer ID.
# No certificate is added to login/system keychains. No system trust setting is changed.
set -euo pipefail
cd "$(dirname "$0")/.."
publisher=${LUMA_PUBLISHER:-"$HOME/.config/luma-direct-publisher"}
folder="$publisher/macos"
key="$folder/signing.key"
cert="$folder/signing.crt"
protect() {
    [[ -d "$publisher" && ! -L "$publisher" && -O "$publisher" && $(stat -f '%Lp' "$publisher") = 700 ]] ||
        { echo "The publisher directory must be owner-only (0700)" >&2; exit 1; }
    case "$(cd "$publisher" && pwd -P)/" in "$(pwd -P)/"*) echo "Keep keys outside the source tree" >&2; exit 1;; esac
}
if [[ $1 == init ]]; then
    umask 077
    mkdir -p "$publisher"
    protect
    mkdir "$folder" # Fail if a signing identity already exists.
    cat > "$folder/signing.cnf" <<'CONFIG'
[req]
distinguished_name=subject
prompt=no
x509_extensions=signing
[subject]
CN=Luma Direct Local Release Signing
[signing]
basicConstraints=critical,CA:FALSE
keyUsage=critical,digitalSignature
extendedKeyUsage=critical,codeSigning
subjectKeyIdentifier=hash
CONFIG
    /usr/bin/openssl req -new -newkey rsa:3072 -sha256 -nodes -x509 -days 7300 \
        -config "$folder/signing.cnf" -keyout "$folder/input.key" -out "$cert"
    /usr/bin/openssl pkcs8 -topk8 -nocrypt -in "$folder/input.key" -out "$key"
    rm "$folder/input.key"
    echo 'Created local macOS signing identity. Keep a secure offline backup of the publisher directory.'
    exit 0
fi
[[ $1 = sign && $# = 2 ]] || { echo 'usage: mac-sign.sh init | sign PATH.app' >&2; exit 2; }
app=$2
if [[ -n ${MAC_IDENTITY:-} ]]; then
    /usr/bin/codesign --force --sign "$MAC_IDENTITY" --options runtime "$app"
elif [[ -d "$folder" || -n ${LUMA_PUBLISHER:-} ]]; then
    protect
    [[ -d "$folder" && ! -L "$folder" && -O "$folder" && $(stat -f '%Lp' "$folder") = 700 &&
        -f "$key" && ! -L "$key" && -O "$key" && $(stat -f '%Lp' "$key") = 600 &&
        -f "$cert" && ! -L "$cert" && -O "$cert" ]] ||
        { echo 'Missing or unsafe macOS release identity' >&2; exit 1; }
    identity=$(/usr/bin/openssl x509 -in "$cert" -noout -fingerprint -sha1 | sed 's/^.*=//;s/://g')
    [[ $identity =~ ^[0-9A-Fa-f]{40}$ ]]
    umask 077
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    signer=${RCODESIGN:-"$PWD/.tools/rcodesign/rcodesign"}
    if [[ ! -x "$signer" ]]; then signer=$(command -v rcodesign || true); fi
    [[ -x "$signer" ]] || { echo "Install rcodesign or set RCODESIGN for local signing" >&2; exit 1; }
    requirement="identifier \"direct.luma.desktop\" and certificate leaf = H\"$identity\""
    /usr/bin/csreq -r="$requirement" -b "$tmp/requirement"
    umask 022
    "$signer" sign --timestamp-url none --code-signature-flags runtime \
        --pem-file "$key" --pem-file "$cert" --code-requirements-file "$tmp/requirement" "$app"
    /usr/bin/codesign --verify --strict --all-architectures "-R=$requirement" "$app"
else
    echo 'Development build only. Ad hoc signatures cannot preserve the installed identity.' >&2
    /usr/bin/codesign --force --sign - --options runtime "$app"
fi
