#!/bin/sh
# Lyn production installer: builds a stripped -O2 compiler and installs the
# binary plus runtime, std reference and SPEC.md under a single prefix.
set -eu

cd "$(dirname "$0")"

if [ -n "${LYN_PREFIX:-}" ]; then
    PREFIX="$LYN_PREFIX"
elif [ -n "${PREFIX:-}" ]; then
    PREFIX="$PREFIX"
elif [ "$(id -u)" -eq 0 ]; then
    PREFIX="/usr/local"
else
    PREFIX="$HOME/.local"
fi

BIN_DIR="$PREFIX/bin"
SHARE_DIR="$PREFIX/share/lyn"
CC="${LYN_CC:-${CC:-cc}}"

command -v "$CC" >/dev/null 2>&1 || {
    echo "lyn: no C compiler found (set LYN_CC or install gcc/clang)" >&2
    exit 1
}

if [ -x "./bin/lyn" ] && [ ! -f compiler/main.c ]; then
    BINARY="./bin/lyn"
    echo "lyn: using prebuilt $BINARY"
else
    echo "lyn: building with $CC (-O2 -s)"
    make -B lyn \
        CC="$CC" \
        CFLAGS="-std=c11 -D_GNU_SOURCE -O2 -s -Wall -Wextra -Wno-unused-parameter" \
        >/dev/null
    BINARY="./lyn"
fi

install -d "$BIN_DIR" "$SHARE_DIR"
install -m 0755 "$BINARY" "$BIN_DIR/lyn"
rm -rf "$SHARE_DIR/runtime" "$SHARE_DIR/std"
cp -R runtime "$SHARE_DIR/runtime"
cp -R std "$SHARE_DIR/std"
install -m 0644 SPEC.md "$SHARE_DIR/SPEC.md"

echo "lyn: installed $BIN_DIR/lyn"
echo "lyn: runtime and std at $SHARE_DIR"
case ":$PATH:" in
    *":$BIN_DIR:"*) ;;
    *) echo "lyn: add $BIN_DIR to PATH, e.g. export PATH=\"$BIN_DIR:\$PATH\"" ;;
esac

LYN_HOME="$SHARE_DIR" "$BIN_DIR/lyn" doctor
