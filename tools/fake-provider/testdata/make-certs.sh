#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Regenerates the fake provider's test certificates: a CA (ca.pem) and a server certificate for
# 127.0.0.1 and localhost (server.pem, server-key.pem), each valid for 100 years. The keys
# protect nothing: they are committed so that a test run needs no OpenSSL. The CA's private key
# is discarded, so a regeneration replaces all three files together.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
days=36500

openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -sha256 \
  -keyout "$work/ca-key.pem" -out ca.pem -days "$days" -subj "/CN=eros-engine-cpp fake provider test CA" \
  -addext "basicConstraints=critical,CA:TRUE" \
  -addext "keyUsage=critical,keyCertSign,cRLSign" \
  -addext "subjectKeyIdentifier=hash"

openssl req -new -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -sha256 \
  -keyout server-key.pem -out "$work/server.csr" -subj "/CN=localhost"

cat >"$work/server.ext" <<'EXT'
basicConstraints=critical,CA:FALSE
keyUsage=critical,digitalSignature
extendedKeyUsage=serverAuth
subjectKeyIdentifier=hash
authorityKeyIdentifier=keyid:always
subjectAltName=DNS:localhost,IP:127.0.0.1
EXT

openssl x509 -req -in "$work/server.csr" -CA ca.pem -CAkey "$work/ca-key.pem" -CAcreateserial \
  -CAserial "$work/ca.srl" -out server.pem -days "$days" -sha256 -extfile "$work/server.ext"

openssl verify -CAfile ca.pem server.pem
