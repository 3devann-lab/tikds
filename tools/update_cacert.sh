#!/bin/sh
# refresh romfs/cacert.pem (Mozilla CA store, MPL-2.0) from curl.se
set -eu
cd "$(dirname "$0")/.."
curl -fsSL -o romfs/cacert.pem.new https://curl.se/ca/cacert.pem
expected=$(curl -fsSL https://curl.se/ca/cacert.pem.sha256 | cut -d' ' -f1)
actual=$(sha256sum romfs/cacert.pem.new | cut -d' ' -f1)
[ "$expected" = "$actual" ] || { echo "checksum mismatch" >&2; rm -f romfs/cacert.pem.new; exit 1; }
mv romfs/cacert.pem.new romfs/cacert.pem
grep -m1 "Certificate data from Mozilla as of" romfs/cacert.pem
