#!/bin/sh
# sync-wasi-host.sh: web/wasi-host.js is a copy of shish's, the single source.
#   sh web/sync-wasi-host.sh           copy it over
#   sh web/sync-wasi-host.sh --check   exit 1 when the copy differs (bytes)
# SHISH_DIR overrides the shish checkout, default ../shish next to this repo.
here=$(cd "$(dirname "$0")" && pwd)
src=${SHISH_DIR:-$here/../../shish}/web/wasi-host.js
dst=$here/wasi-host.js

[ -f "$src" ] || { echo "sync-wasi-host: no $src" >&2; exit 2; }

case $1 in
  --check)
    cmp -s "$src" "$dst" && exit 0
    echo "sync-wasi-host: web/wasi-host.js differs from $src, run: sh web/sync-wasi-host.sh" >&2
    exit 1
    ;;
  '')
    cp "$src" "$dst"
    ;;
  *)
    echo "usage: $0 [--check]" >&2
    exit 2
    ;;
esac
