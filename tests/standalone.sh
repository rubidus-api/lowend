#!/bin/sh
# standalone.sh - lowend stands on its own: it builds and passes its tests with no sibling project beside it.
# Copies the public tree (no build/, no operating docs) into a fresh temporary directory and
# runs `make test-core` there.
set -eu
cc=${1:-cc}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lowend-standalone.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM
mkdir "$tmp/lowend"
for p in Makefile README.md README.ko.md include src tests vendor; do cp -R "$p" "$tmp/lowend/"; done
mkdir "$tmp/lowend/docs" && cp -R docs/manual "$tmp/lowend/docs/"
if (cd "$tmp/lowend" && make -s -j4 test-core CC="$cc" >"$tmp/log" 2>&1); then
    printf 'standalone: ok (make test-core in a lone copy, no sibling project)\n'
else
    printf 'standalone: FAIL\n'; cat "$tmp/log"; exit 1
fi
