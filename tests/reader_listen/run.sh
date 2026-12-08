#!/usr/bin/env bash
# 主機端測試：續聽錨點與章號解析（只需要 g++）
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
g++ -std=c++17 -Wall -Wextra -O1 -I "$ROOT/main" -o "$TMP/t" "$ROOT/tests/reader_listen/listen_host_test.cc"
"$TMP/t"
