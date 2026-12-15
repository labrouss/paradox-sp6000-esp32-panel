#!/usr/bin/env bash
# Self-signed ECDSA P-256 certificate for the ESP32 HTTPS server (fast handshakes on the ESP32).
# Usage: tools/gen_cert.sh [hostname] [ip]
set -euo pipefail
HOST="${1:-paradox-panel.local}"
IP="${2:-}"
DIR="$(cd "$(dirname "$0")/.." && pwd)/data/cert"
mkdir -p "$DIR"
SAN="DNS:${HOST}"
[ -n "$IP" ] && SAN="${SAN},IP:${IP}"
openssl ecparam -name prime256v1 -genkey -noout -out "$DIR/key.pem"
openssl req -new -x509 -key "$DIR/key.pem" -out "$DIR/cert.pem" -days 3650 \
  -subj "/CN=${HOST}" -addext "subjectAltName=${SAN}"
echo "Wrote $DIR/cert.pem and key.pem (SAN: ${SAN})"
