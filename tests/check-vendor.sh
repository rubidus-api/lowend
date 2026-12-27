#!/bin/sh
# check-vendor.sh - the vendored proven copy is exactly the files listed in
# vendor/proven.sha256, byte for byte, with nothing added. Needs no upstream checkout.
set -eu
cd vendor/proven
sha256sum --quiet -c ../proven.sha256
listed=$(awk '{print $2}' ../proven.sha256 | sed 's|^\./||' | sort)
present=$(find . -type f | sed 's|^\./||' | sort)
if [ "$listed" != "$present" ]; then
    printf 'check-vendor: FAIL file list differs from vendor/proven.sha256\n'
    printf '%s\n' "$listed" >/tmp/.lowend-listed.$$; printf '%s\n' "$present" | diff /tmp/.lowend-listed.$$ - || true
    rm -f /tmp/.lowend-listed.$$
    exit 1
fi
printf 'check-vendor: ok (%s files match vendor/proven.sha256)\n' "$(printf '%s\n' "$listed" | wc -l | tr -d ' ')"
