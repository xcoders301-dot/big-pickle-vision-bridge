#!/bin/sh
# Build & install both native aarch64 helpers.
set -e
PREFIX="${PREFIX:-/usr/local/bin}"

gcc -O2 -Wall -Wextra -o readimg readimg.c -ldl
gcc -O2 -Wall -Wextra -o probe-chatimg probe_chatimg.c -ldl

install -m755 readimg "$PREFIX/readimg"
install -m755 probe-chatimg "$PREFIX/probe-chatimg"

echo "Installed: $PREFIX/readimg, $PREFIX/probe-chatimg"
