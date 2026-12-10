#!/bin/sh
# fails when web/wasi-host.js is not byte-identical to shish's web/wasi-host.js
cd "$(dirname "$0")/.." || exit 2
if sh web/sync-wasi-host.sh --check; then
  echo "PASS web/wasi-host.js matches shish"
else
  echo "FAIL web/wasi-host.js"
  exit 1
fi
