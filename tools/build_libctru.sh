#!/bin/sh
# rebuild library/libctru/lib from the fork in library/libctru/source
# run inside the devkitarm container, e.g.
#   docker run --rm -v "$PWD":/src -w /src devkitpro/devkitarm:20260610 tools/build_libctru.sh
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
cp -r library/libctru/source/libctru/. "$work"
# newer GCC warns about code in the fork, don't fail on it
sed -i 's/ -Werror//' "$work/Makefile"
make -C "$work" -j2
cp "$work/lib/libctru.a" "$work/lib/libctrud.a" library/libctru/lib/
rm -rf "$work"
echo "library/libctru/lib updated"
