#!/usr/bin/env bash
# Host-side unit tests for the portable protocol and crypto code (no ESP32 needed).
set -euo pipefail
cd "$(dirname "$0")/.."
g++ -std=c++17 -Wall -Wextra -O1 -o /tmp/px_host_test test/host_test.cpp src/protocol.cpp src/crypto_util.cpp
/tmp/px_host_test
