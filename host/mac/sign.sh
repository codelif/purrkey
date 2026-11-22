#!/bin/sh
# usage: sign.sh BUNDLE [codesign args]
# signs with a local self-signed identity so tcc grants survive rebuilds, makes it on first run.
# the identity lives in its own keychain, its random password in the login keychain.
set -eu
dir="$HOME/.local/share/purrkeyd"
kc="$dir/sign.keychain-db"
svc=purrkeyd-sign
cn=purrkeyd-local

if [ ! -f "$kc" ]; then
    mkdir -p "$dir"
    chmod 700 "$dir"
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    pw=$(openssl rand -hex 24)
    pp=$(openssl rand -hex 24)
    cat >"$tmp/x.cnf" <<EOF
[req]
distinguished_name = dn
prompt = no
[dn]
CN = $cn
[ext]
basicConstraints = critical,CA:false
keyUsage = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
EOF
    openssl req -x509 -newkey rsa:3072 -nodes -keyout "$tmp/k.pem" -out "$tmp/c.pem" -days 36500 \
        -config "$tmp/x.cnf" -extensions ext 2>/dev/null
    openssl pkcs12 -export -legacy -inkey "$tmp/k.pem" -in "$tmp/c.pem" -out "$tmp/id.p12" -passout "pass:$pp"
    security add-generic-password -U -a "$USER" -s "$svc" -w "$pw" -T /usr/bin/security
    security create-keychain -p "$pw" "$kc"
    security set-keychain-settings "$kc"
    security import "$tmp/id.p12" -k "$kc" -P "$pp" -T /usr/bin/codesign >/dev/null
    security set-key-partition-list -S apple-tool:,apple: -s -k "$pw" "$kc" >/dev/null
    rm -rf "$tmp"
    trap - EXIT
    echo "sign.sh: made identity $cn in $kc"
fi

pw=$(security find-generic-password -a "$USER" -s "$svc" -w)
security unlock-keychain -p "$pw" "$kc"
hash=$(security find-identity -p codesigning "$kc" | awk -v cn="\"$cn\"" '$3 == cn { print $2; exit }')

# codesign only sees identities in the search list, so add ours just for the signing call
old=$(security list-keychains -d user | sed 's/^ *"//; s/"$//')
restore() {
    printf '%s\n' "$old" | tr '\n' '\0' | xargs -0 security list-keychains -d user -s
    security lock-keychain "$kc"
}
trap restore EXIT
printf '%s\n%s\n' "$old" "$kc" | tr '\n' '\0' | xargs -0 security list-keychains -d user -s

bundle=$1
shift
codesign --force --sign "$hash" "$@" "$bundle"
