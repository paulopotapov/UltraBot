#!/usr/bin/env bash
# Creates the development secrets in ultrabotOS/secrets/ (git-ignored, mode 0600).
# Existing files are kept, so running it again only fills in what is missing.
#
#   security/setup.sh            create missing secrets
#   security/setup.sh --check    verify files, modes, certificate chains and names; change nothing
#   security/setup.sh --renew-server   replace the server certificate and its key
set -euo pipefail
umask 077

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
secrets="${UBOS_SECRETS_DIR:-$root/secrets}"
ca_days=825
server_days=397

die() { echo "security/setup: $*" >&2; exit 1; }

# /workspaces has default ACLs, which make the kernel ignore umask: set every mode explicitly.
private() { chmod 0600 "$@"; }
public() { chmod 0644 "$@"; }

new_ca() { # name, common name
  local key="$secrets/$1.key" cert="$secrets/$1.crt"
  if [[ -s "$key" && -s "$cert" ]]; then return; fi
  [[ ! -e "$key" && ! -e "$cert" ]] || die "only one of $1.key and $1.crt exists: move it away first"
  install -m 0600 /dev/null "$key"
  openssl ecparam -name prime256v1 -genkey -noout -out "$key"
  openssl req -x509 -new -sha256 -key "$key" -days "$ca_days" -out "$cert" \
    -subj "/O=ultrabotOS development/CN=$2" \
    -addext "basicConstraints=critical,CA:TRUE,pathlen:0" \
    -addext "keyUsage=critical,keyCertSign,cRLSign" \
    -addext "subjectKeyIdentifier=hash"
  private "$key"; public "$cert"
  echo "created $1.key and $1.crt"
}

# Writes both files only when they are complete, so a failure leaves the present pair in place.
issue_server_certificate() {
  local work
  work="$(mktemp -d -p "$secrets")"
  # shellcheck disable=SC2064  # the folder of this call
  trap "rm -rf '$work'" EXIT
  openssl ecparam -name prime256v1 -genkey -noout -out "$work/key"
  openssl req -new -sha256 -key "$work/key" -subj "/O=ultrabotOS development/CN=server" -out "$work/csr"
  printf '%s\n' \
    "basicConstraints=critical,CA:FALSE" \
    "keyUsage=critical,digitalSignature" \
    "extendedKeyUsage=serverAuth" \
    "subjectAltName=DNS:server,DNS:localhost,IP:127.0.0.1" \
    "authorityKeyIdentifier=keyid" >"$work/ext"
  openssl x509 -req -sha256 -in "$work/csr" -CA "$secrets/dev-ca.crt" -CAkey "$secrets/dev-ca.key" \
    -set_serial "0x$(openssl rand -hex 16 | sed 's/^./4/')" -days "$server_days" \
    -extfile "$work/ext" -out "$work/crt" 2>/dev/null
  openssl verify -CAfile "$secrets/dev-ca.crt" -purpose sslserver "$work/crt" >/dev/null || die "the new certificate is not valid"
  private "$work/key"; public "$work/crt"
  mv "$work/key" "$secrets/server.key"
  mv "$work/crt" "$secrets/server.crt"
  rm -rf "$work"
  trap - EXIT
}

new_server_certificate() {
  local key="$secrets/server.key" cert="$secrets/server.crt"
  if [[ -s "$key" && -s "$cert" ]]; then return; fi
  [[ ! -e "$key" && ! -e "$cert" ]] || die "only one of server.key and server.crt exists: move it away first"
  issue_server_certificate
  echo "created server.key and server.crt"
}

# The robots trust the CA, not this certificate, so nothing changes on them.
renew_server_certificate() {
  local ends
  [[ -s "$secrets/dev-ca.key" && -s "$secrets/dev-ca.crt" ]] || die "dev-ca is missing: run security/setup.sh first"
  openssl x509 -in "$secrets/dev-ca.crt" -noout -checkend $((server_days * 86400)) >/dev/null ||
    echo "note: dev-ca.crt ends before the new certificate, on $(openssl x509 -in "$secrets/dev-ca.crt" -noout -enddate | cut -d= -f2)"
  issue_server_certificate
  ends="$(openssl x509 -in "$secrets/server.crt" -noout -enddate | cut -d= -f2)"
  echo "server.crt is new and ends on $ends"
  echo "The server reads it at its next start: scripts/compose.sh up -d --force-recreate --no-deps server"
}

new_password() { # file
  local file="$secrets/$1"
  if [[ -s "$file" ]]; then return; fi
  install -m 0600 /dev/null "$file"
  # Hex needs no escaping in the database URL. No trailing newline: some readers do not trim it.
  printf '%s' "$(openssl rand -hex 24)" >"$file"
  private "$file"
  echo "created $1"
}

new_signing_key() {
  local signing="$secrets/signing" trusted="$secrets/trusted-keys"
  mkdir -p "$signing" "$trusted"
  chmod 0700 "$signing"; chmod 0755 "$trusted"
  if compgen -G "$signing/*.key" >/dev/null; then return; fi
  "$root/scripts/ubosctl.sh" keygen --out "$signing" >/dev/null
  compgen -G "$signing/*.key" >/dev/null || die "ubosctl keygen wrote no .key file in $signing"
  private "$signing"/*.key
  # Only the public half leaves this folder; containers mount trusted-keys, never signing.
  install -m 0644 "$signing"/*.pub "$trusted/"
  echo "created the release signing key"
}

check() {
  local failures=0 file key_id
  bad() { echo "FAIL $*"; failures=$((failures + 1)); }
  for file in dev-ca.key device-ca.key server.key db_password db_url admin_password operator_password viewer_password; do
    [[ -s "$secrets/$file" ]] || { bad "$file is missing"; continue; }
    [[ "$(stat -c %a "$secrets/$file")" == 600 ]] || bad "$file is not mode 0600"
  done
  for file in "$secrets"/signing/*.key; do
    [[ -s "$file" ]] || { bad "signing key is missing"; continue; }
    [[ "$(stat -c %a "$file")" == 600 ]] || bad "signing key is not mode 0600"
  done
  openssl verify -CAfile "$secrets/dev-ca.crt" -purpose sslserver "$secrets/server.crt" >/dev/null || bad "server.crt chain"
  openssl verify -CAfile "$secrets/device-ca.crt" "$secrets/server.crt" >/dev/null 2>&1 && bad "device CA must not vouch for the server"
  for file in server localhost; do
    openssl x509 -in "$secrets/server.crt" -noout -checkhost "$file" | grep -q 'does match' || bad "server.crt lacks $file"
  done
  openssl x509 -in "$secrets/server.crt" -noout -checkip 127.0.0.1 | grep -q 'does match' || bad "server.crt lacks 127.0.0.1"
  openssl x509 -in "$secrets/server.crt" -noout -checkend 86400 >/dev/null || bad "server.crt expires within a day: run security/setup.sh --renew-server"
  for file in "$secrets"/trusted-keys/*.pub; do
    [[ -s "$file" ]] || { bad "no trusted key"; continue; }
    key_id="$(base64 -d <"$file" | sha256sum | cut -c1-16)"
    [[ "$(basename "$file" .pub)" == "$key_id" ]] || bad "$(basename "$file") is not named after its key id $key_id"
    [[ "$(base64 -d <"$file" | wc -c)" == 32 ]] || bad "$(basename "$file") is not a raw Ed25519 key"
  done
  if git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    [[ -z "$(git -C "$root" ls-files -- "$secrets" 2>/dev/null)" ]] || bad "secrets are tracked by git"
  fi
  [[ "$failures" == 0 ]] || return 1
  echo "secrets: ok"
}

command -v openssl >/dev/null || die "openssl is required"
case "${1:-}" in
  --check) check ;;
  --renew-server) renew_server_certificate ;;
  "")
    mkdir -p "$secrets"
    chmod 0700 "$secrets"
    new_ca dev-ca "ultrabotOS development CA"
    new_ca device-ca "ultrabotOS development device CA"
    new_server_certificate
    for name in db_password admin_password operator_password viewer_password; do new_password "$name"; done
    if [[ ! -s "$secrets/db_url" ]]; then
      install -m 0600 /dev/null "$secrets/db_url"
      printf 'postgres://ubos:%s@postgres:5432/ubos?sslmode=disable' "$(<"$secrets/db_password")" >"$secrets/db_url"
      private "$secrets/db_url"
      echo "created db_url"
    fi
    new_signing_key
    check
    ;;
  *) die "unknown argument $1" ;;
esac
