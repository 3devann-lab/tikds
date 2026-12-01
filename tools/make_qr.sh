#!/bin/sh
# QR code for FBI remote install of the latest release
set -eu
cd "$(dirname "$0")/.."
qrencode -s 8 -m 2 -o docs/install-qr.png "https://github.com/3devann-lab/tikds/releases/latest/download/ShortTube3DS.cia"
echo "docs/install-qr.png written"
