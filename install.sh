#!/bin/sh
# Copyright 2026 Exelyn-Research. Apache-2.0.
# Lyn installer for a local checkout, an extracted release tarball, or:
#   curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.2.0/install.sh | sh
set -eu

REPO="${LYN_REPO:-Exelyn-Research/lyn-lang}"
VERSION="${LYN_VERSION:-latest}"
ASSET="lyn-linux-x86_64.tar.gz"
TMP_DIR=""

cleanup() {
    if [ -n "$TMP_DIR" ]; then
        rm -rf "$TMP_DIR"
    fi
}
trap cleanup EXIT INT TERM HUP

say() {
    printf 'lyn: %s\n' "$*"
}

die() {
    printf 'lyn: %s\n' "$*" >&2
    exit 1
}

download() {
    url=$1
    out=$2
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL "$url" -o "$out"
    elif command -v wget >/dev/null 2>&1; then
        wget -qO "$out" "$url"
    else
        die "curl or wget is required for a remote install"
    fi
}

find_install_dir() {
    for dir in "$TMP_DIR" "$TMP_DIR"/*; do
        if [ -f "$dir/install.sh" ]; then
            printf '%s\n' "$dir"
            return 0
        fi
    done
    return 1
}

resolve_tag() {
    if [ "$VERSION" != "latest" ]; then
        printf '%s\n' "$VERSION"
        return 0
    fi
    meta="$TMP_DIR/release.json"
    if download "https://api.github.com/repos/$REPO/releases/latest" "$meta" 2>/dev/null; then
        tag=$(sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$meta" | head -n 1)
        if [ -n "$tag" ]; then
            printf '%s\n' "$tag"
            return 0
        fi
    fi
    printf 'v1.2.0\n'
}

script_dir=$(CDPATH= cd "$(dirname "$0")" 2>/dev/null && pwd || pwd)

# Mode B: local checkout or extracted tarball.
if [ -f "$script_dir/compiler/main.c" ] || [ -f "$script_dir/bin/lyn" ]; then
    cd "$script_dir"
elif [ -f compiler/main.c ] || [ -f bin/lyn ]; then
    :
else
    # Mode A: curl | sh from an arbitrary directory.
    TMP_DIR=$(mktemp -d 2>/dev/null || mktemp -d -t lyn) ||
        die "cannot create a temporary directory"
    [ -n "$TMP_DIR" ] || die "cannot create a temporary directory"

    os=$(uname -s 2>/dev/null || printf unknown)
    arch=$(uname -m 2>/dev/null || printf unknown)
    say "no local checkout found; installing from a release"

    if [ "$os" = "Linux" ] && [ "$arch" = "x86_64" ]; then
        if [ -n "${LYN_RELEASE_URL:-}" ]; then
            url="$LYN_RELEASE_URL"
        else
            tag=$(resolve_tag)
            url="https://github.com/$REPO/releases/download/$tag/$ASSET?raw=1&ts=$(date +%s)"
        fi
        archive="$TMP_DIR/$ASSET"
        if download "$url" "$archive" 2>/dev/null && tar -xzf "$archive" -C "$TMP_DIR" 2>/dev/null; then
            src_dir=$(find_install_dir) || die "release archive has no install.sh"
            sh "$src_dir/install.sh"
            exit $?
        fi
        say "release download failed; building from source"
    else
        say "no prebuilt release for $os/$arch; building from source"
    fi

    # Source fallback keeps macOS and non-x86_64 hosts working.
    if [ -n "${LYN_SOURCE_URL:-}" ]; then
        src_url="$LYN_SOURCE_URL"
    elif [ "$VERSION" = "latest" ]; then
        src_url="https://codeload.github.com/$REPO/tar.gz/refs/heads/main"
    else
        src_url="https://codeload.github.com/$REPO/tar.gz/refs/tags/$VERSION"
    fi
    src_archive="$TMP_DIR/source.tar.gz"
    download "$src_url" "$src_archive" || die "cannot download Lyn source"
    tar -xzf "$src_archive" -C "$TMP_DIR" || die "cannot extract Lyn source"
    src_dir=$(find_install_dir) || die "source archive has no install.sh"
    sh "$src_dir/install.sh"
    exit $?
fi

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

install_editor_support() {
    [ -d editors ] || return 0
    say "installing editor syntax, MIME type, and file icon"

    rm -rf "$SHARE_DIR/editors"
    cp -R editors "$SHARE_DIR/editors"
    chmod -R a+rX "$SHARE_DIR/editors"

    if [ -f assets/logo.svg ]; then
        icon_dir="$PREFIX/share/icons/hicolor/scalable/mimetypes"
        install -d "$icon_dir"
        install -m 0644 assets/logo.svg "$icon_dir/text-x-lyn.svg"
        if command -v gtk-update-icon-cache >/dev/null 2>&1 &&
            [ -d "$PREFIX/share/icons/hicolor" ]; then
            gtk-update-icon-cache -f -t "$PREFIX/share/icons/hicolor" >/dev/null 2>&1 || true
        fi
    fi

    if [ -f editors/mime/lyn-mime.xml ]; then
        mime_dir="$PREFIX/share/mime/packages"
        install -d "$mime_dir"
        install -m 0644 editors/mime/lyn-mime.xml "$mime_dir/lyn-mime.xml"
        if command -v update-mime-database >/dev/null 2>&1; then
            update-mime-database "$PREFIX/share/mime" >/dev/null 2>&1 || true
        fi
    fi

    [ -n "${HOME:-}" ] && [ -d "$HOME" ] && [ -w "$HOME" ] || return 0
    xdg_config="${XDG_CONFIG_HOME:-$HOME/.config}"

    if [ -f editors/nano/lyn.nanorc ]; then
        install -d "$xdg_config/nano"
        install -m 0644 editors/nano/lyn.nanorc "$xdg_config/nano/lyn.nanorc"
        if command -v nano >/dev/null 2>&1; then
            nanorc="$HOME/.nanorc"
            include_line="include \"$xdg_config/nano/lyn.nanorc\""
            if [ ! -f "$nanorc" ] || ! grep -Fq "$include_line" "$nanorc"; then
                printf '\n%s\n' "$include_line" >>"$nanorc"
            fi
        fi
    fi

    if [ -f editors/vim/syntax/lyn.vim ]; then
        for root in "$HOME/.vim" "$xdg_config/nvim"; do
            install -d "$root/syntax" "$root/ftdetect"
            install -m 0644 editors/vim/syntax/lyn.vim "$root/syntax/lyn.vim"
            install -m 0644 editors/vim/ftdetect/lyn.vim "$root/ftdetect/lyn.vim"
        done
    fi

    if [ -f editors/sublime/Lyn.sublime-syntax ]; then
        install -d "$xdg_config/bat/syntaxes"
        install -m 0644 editors/sublime/Lyn.sublime-syntax \
            "$xdg_config/bat/syntaxes/Lyn.sublime-syntax"
        if command -v bat >/dev/null 2>&1; then
            bat cache --build >/dev/null 2>&1 || true
        fi
    fi
}

if [ -f "./bin/lyn" ] && [ ! -f compiler/main.c ]; then
    BINARY="./bin/lyn"
    say "using prebuilt $BINARY"
else
    command -v make >/dev/null 2>&1 || die "make is required to build from source"
    command -v "$CC" >/dev/null 2>&1 ||
        die "no C compiler found (set LYN_CC or install gcc/clang)"
    say "building with $CC (-O2 -s)"
    make -B lyn \
        CC="$CC" \
        CFLAGS="-std=c11 -D_GNU_SOURCE -O2 -s -Wall -Wextra -Wno-unused-parameter" \
        >/dev/null
    BINARY="./lyn"
fi

[ -d runtime ] || die "runtime/ is missing"
[ -d std ] || die "std/ is missing"
[ -f SPEC.md ] || die "SPEC.md is missing"

install -d "$BIN_DIR" "$SHARE_DIR"
install -m 0755 "$BINARY" "$BIN_DIR/lyn"
rm -rf "$SHARE_DIR/runtime" "$SHARE_DIR/std"
cp -R runtime "$SHARE_DIR/runtime"
cp -R std "$SHARE_DIR/std"
chmod -R a+rX "$SHARE_DIR/runtime" "$SHARE_DIR/std"
install -m 0644 SPEC.md "$SHARE_DIR/SPEC.md"
install_editor_support

say "installed $BIN_DIR/lyn"
say "runtime and std at $SHARE_DIR"
case ":$PATH:" in
    *":$BIN_DIR:"*) ;;
    *) say "add $BIN_DIR to PATH, e.g. export PATH=\"$BIN_DIR:\$PATH\"" ;;
esac

if ! LYN_HOME="$SHARE_DIR" "$BIN_DIR/lyn" doctor; then
    say "installed, but lyn doctor reported a missing host dependency"
fi
