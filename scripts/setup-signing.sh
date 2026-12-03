#!/bin/bash
# One-time setup: creates a self-signed code-signing identity in its own keychain so rebuilds keep the same
# signature (macOS then keeps the permissions you granted, e.g. access to Documents).
# Uses a dedicated keychain with a generated password, so your login keychain and password are never touched.
set -euo pipefail
NAME="Worktree Manager Local"
KC="$HOME/Library/Keychains/worktree-manager-signing.keychain-db"
STATE="$HOME/.worktree-manager"; PWF="$STATE/signing.pw"

if [ -f "$KC" ] && security find-identity -p codesigning "$KC" 2>/dev/null | grep -q "\"$NAME\""; then
  echo "Signing identity already set up."; exit 0
fi
mkdir -p "$STATE"; chmod 700 "$STATE"
[ -f "$PWF" ] || { /usr/bin/openssl rand -hex 24 > "$PWF"; chmod 600 "$PWF"; }
PW=$(cat "$PWF")
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
cat > "$W/cs.cnf" <<CNF
[req]
distinguished_name = dn
x509_extensions = ext
prompt = no
[dn]
CN = $NAME
[ext]
basicConstraints = critical,CA:false
keyUsage = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
subjectKeyIdentifier = hash
CNF
/usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/key.pem" -out "$W/cert.pem" -days 3650 -config "$W/cs.cnf" 2>/dev/null
/usr/bin/openssl pkcs12 -export -inkey "$W/key.pem" -in "$W/cert.pem" -name "$NAME" -out "$W/id.p12" -passout "pass:$PW"
rm -f "$KC"
security create-keychain -p "$PW" "$KC"
security set-keychain-settings "$KC"            # never auto-lock
security unlock-keychain -p "$PW" "$KC"
security import "$W/id.p12" -k "$KC" -P "$PW" -T /usr/bin/codesign >/dev/null
security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$PW" "$KC" >/dev/null
echo "Created signing identity \"$NAME\" in $KC"
