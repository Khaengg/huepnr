#!/bin/bash
# Makes dist/huepnr-<version>-linux-x86_64.zip: the files of the last commit and a static binary in
# build/huepnr, so that the archive works without a compiler.
set -e
cd "$(dirname "$0")/.."
version=$(sed -n 's/^project(huepnr VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
name=huepnr-$version
make static
rm -rf "dist/$name"
mkdir -p "dist/$name/build"
git archive HEAD | tar -x -C "dist/$name"
cp build/static/huepnr "dist/$name/build/"
cat > "dist/$name/build/README.txt" <<END
huepnr is a static binary for x86-64 Linux, made with "make static" from the sources in this archive.
"make" replaces it by one for your machine.

It contains Tcl 8.6 and zlib, whose licences are in licence-tcl.txt and licence-zlib.txt, and the GNU C
library, which is under the LGPL 2.1: to use another version of it, run "make static" on a system that has it.
END
cp /usr/share/doc/libtcl8.6/copyright "dist/$name/build/licence-tcl.txt"
cp /usr/share/doc/zlib1g-dev/copyright "dist/$name/build/licence-zlib.txt"
cd dist
rm -f "$name-linux-x86_64.zip"
zip -qr "$name-linux-x86_64.zip" "$name"
ls -l "$name-linux-x86_64.zip"
