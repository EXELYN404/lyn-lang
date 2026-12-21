#!/bin/sh
# Copyright 2026 Exelyn-Research. Apache-2.0.
# Lyn installer for a local checkout, an extracted release archive, or:
#   curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.3.0/install.sh | sh
set -eu

REPO="${LYN_REPO:-Exelyn-Research/lyn-lang}"
VERSION="${LYN_VERSION:-latest}"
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

host_os() {
    if [ -n "${LYN_UNAME_S:-}" ]; then
        printf '%s\n' "$LYN_UNAME_S"
    else
        uname -s 2>/dev/null || printf 'unknown\n'
    fi
}

host_arch() {
    if [ -n "${LYN_UNAME_M:-}" ]; then
        printf '%s\n' "$LYN_UNAME_M"
    else
        uname -m 2>/dev/null || printf 'unknown\n'
    fi
}

asset_for_host() {
    case "$1:$2" in
        Linux:x86_64|Linux:amd64) printf '%s\n' "lyn-linux-x86_64.tar.gz" ;;
        Linux:aarch64|Linux:arm64) printf '%s\n' "lyn-linux-aarch64.tar.gz" ;;
        Darwin:arm64|Darwin:aarch64) printf '%s\n' "lyn-darwin-arm64.tar.gz" ;;
        Darwin:x86_64|Darwin:amd64) printf '%s\n' "lyn-darwin-x86_64.tar.gz" ;;
        *) return 1 ;;
    esac
}

find_release_root() {
    for dir in "$TMP_DIR" "$TMP_DIR"/*; do
        if [ -f "$dir/bin/lyn" ] &&
            { [ -d "$dir/share/lyn/runtime" ] || [ -d "$dir/runtime" ]; }; then
            printf '%s\n' "$dir"
            return 0
        fi
    done
    return 1
}

find_source_root() {
    for dir in "$TMP_DIR" "$TMP_DIR"/*; do
        if [ -f "$dir/compiler/main.c" ] && [ -d "$dir/runtime" ] &&
            [ -d "$dir/std" ]; then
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
    printf 'v1.3.0\n'
}

verify_sha256() {
    archive=$1
    checksum=$2
    expected=$(awk 'NR == 1 { print $1 }' "$checksum" | tr 'A-F' 'a-f')
    case "$expected" in
        [0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]*)
            [ "${#expected}" -eq 64 ] || return 1
            ;;
        *) return 1 ;;
    esac
    if command -v sha256sum >/dev/null 2>&1; then
        actual=$(sha256sum "$archive" | awk '{ print $1 }' | tr 'A-F' 'a-f')
    elif command -v shasum >/dev/null 2>&1; then
        actual=$(shasum -a 256 "$archive" | awk '{ print $1 }' | tr 'A-F' 'a-f')
    else
        say "sha256sum or shasum is required to verify a release archive"
        return 1
    fi
    [ "$actual" = "$expected" ]
}

script_dir=$(CDPATH= cd "$(dirname "$0")" 2>/dev/null && pwd || pwd)
ROOT=""
MODE=""

# Local source checkout.
if [ -f "$script_dir/compiler/main.c" ]; then
    ROOT="$script_dir"
    MODE="source"
# Local extracted prebuilt archive.
elif [ -f "$script_dir/bin/lyn" ]; then
    ROOT="$script_dir"
    MODE="prebuilt"
else
    # Remote install: prefer the native archive, then fall back to source.
    TMP_DIR=$(mktemp -d 2>/dev/null || mktemp -d -t lyn) ||
        die "cannot create a temporary directory"
    [ -n "$TMP_DIR" ] || die "cannot create a temporary directory"

    os=$(host_os)
    arch=$(host_arch)
    asset=""
    if asset=$(asset_for_host "$os" "$arch" 2>/dev/null); then
        say "no local checkout found; trying $os/$arch prebuilt release"
        if [ -n "${LYN_RELEASE_URL:-}" ]; then
            release_url=$LYN_RELEASE_URL
            case "$release_url" in
                *'{asset}'*)
                    release_url=$(printf '%s\n' "$release_url" | sed "s|{asset}|$asset|g")
                    ;;
                */)
                    release_url="${release_url}${asset}"
                    ;;
            esac
        else
            tag=$(resolve_tag)
            release_url="https://github.com/$REPO/releases/download/$tag/$asset"
        fi
        archive="$TMP_DIR/$asset"
        checksum="$archive.sha256"
        if download "$release_url" "$archive" 2>/dev/null &&
            download "$release_url.sha256" "$checksum" 2>/dev/null &&
            verify_sha256 "$archive" "$checksum" &&
            tar -xzf "$archive" -C "$TMP_DIR" 2>/dev/null; then
            if root=$(find_release_root); then
                ROOT="$root"
                MODE="prebuilt"
            fi
        fi
        if [ -z "$ROOT" ]; then
            say "native release unavailable or checksum failed; building from source"
        fi
    else
        say "no native prebuilt release for $os/$arch; building from source"
    fi

    if [ -z "$ROOT" ]; then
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
        ROOT=$(find_source_root) || die "source archive has no compiler sources"
        MODE="source"
    fi
fi

[ -n "$ROOT" ] || die "cannot locate a Lyn installation root"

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

cd "$ROOT"

install_editor_support() {
    editor_root=$1
    [ -n "$editor_root" ] && [ -d "$editor_root" ] || return 0
    say "installing editor syntax, MIME type, and file icon"

    rm -rf "$SHARE_DIR/editors"
    cp -R "$editor_root" "$SHARE_DIR/editors"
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

    if [ -f "$editor_root/mime/lyn-mime.xml" ]; then
        mime_dir="$PREFIX/share/mime/packages"
        install -d "$mime_dir"
        install -m 0644 "$editor_root/mime/lyn-mime.xml" "$mime_dir/lyn-mime.xml"
        if command -v update-mime-database >/dev/null 2>&1; then
            update-mime-database "$PREFIX/share/mime" >/dev/null 2>&1 || true
        fi
    fi

    [ -n "${HOME:-}" ] && [ -d "$HOME" ] && [ -w "$HOME" ] || return 0
    xdg_config="${XDG_CONFIG_HOME:-$HOME/.config}"

    if [ -f "$editor_root/nano/lyn.nanorc" ]; then
        install -d "$xdg_config/nano"
        install -m 0644 "$editor_root/nano/lyn.nanorc" "$xdg_config/nano/lyn.nanorc"
        if command -v nano >/dev/null 2>&1; then
            nanorc="$HOME/.nanorc"
            include_line="include \"$xdg_config/nano/lyn.nanorc\""
            if [ ! -f "$nanorc" ] || ! grep -Fq "$include_line" "$nanorc"; then
                printf '\n%s\n' "$include_line" >>"$nanorc"
            fi
        fi
    fi

    if [ -f "$editor_root/vim/syntax/lyn.vim" ]; then
        for root in "$HOME/.vim" "$xdg_config/nvim"; do
            install -d "$root/syntax" "$root/ftdetect"
            install -m 0644 "$editor_root/vim/syntax/lyn.vim" "$root/syntax/lyn.vim"
            install -m 0644 "$editor_root/vim/ftdetect/lyn.vim" "$root/ftdetect/lyn.vim"
        done
    fi

    if [ -f "$editor_root/sublime/Lyn.sublime-syntax" ]; then
        install -d "$xdg_config/bat/syntaxes"
        install -m 0644 "$editor_root/sublime/Lyn.sublime-syntax" \
            "$xdg_config/bat/syntaxes/Lyn.sublime-syntax"
        if command -v bat >/dev/null 2>&1; then
            bat cache --build >/dev/null 2>&1 || true
        fi
    fi
}

if [ "$MODE" = "source" ]; then
    command -v make >/dev/null 2>&1 || die "make is required to build from source"
    command -v "$CC" >/dev/null 2>&1 ||
        die "no C compiler found (set LYN_CC or install gcc/clang)"
    say "building with $CC (-O2 -s)"
    make -B lyn \
        CC="$CC" \
        CFLAGS="-std=c11 -D_GNU_SOURCE -O2 -s -Wall -Wextra -Wno-unused-parameter" \
        >/dev/null
    BINARY="./lyn"
    RUNTIME_SRC="./runtime"
    STD_SRC="./std"
    SPEC_SRC="./SPEC.md"
    EDITOR_ROOT="./editors"
else
    BINARY="$ROOT/bin/lyn"
    [ -x "$BINARY" ] || die "release archive has no executable bin/lyn"
    if [ -d "$ROOT/share/lyn/runtime" ]; then
        RUNTIME_SRC="$ROOT/share/lyn/runtime"
        STD_SRC="$ROOT/share/lyn/std"
        SPEC_SRC="$ROOT/share/lyn/SPEC.md"
    else
        RUNTIME_SRC="$ROOT/runtime"
        STD_SRC="$ROOT/std"
        SPEC_SRC="$ROOT/SPEC.md"
    fi
    if [ -d "$ROOT/editors" ]; then
        EDITOR_ROOT="$ROOT/editors"
    elif [ -d "$ROOT/share/lyn/editors" ]; then
        EDITOR_ROOT="$ROOT/share/lyn/editors"
    else
        EDITOR_ROOT=""
    fi
fi

[ -d "$RUNTIME_SRC" ] || die "runtime/ is missing"
[ -d "$STD_SRC" ] || die "std/ is missing"
[ -f "$SPEC_SRC" ] || die "SPEC.md is missing"

install -d "$BIN_DIR" "$SHARE_DIR"
install -m 0755 "$BINARY" "$BIN_DIR/lyn"
rm -rf "$SHARE_DIR/runtime" "$SHARE_DIR/std"
cp -R "$RUNTIME_SRC" "$SHARE_DIR/runtime"
cp -R "$STD_SRC" "$SHARE_DIR/std"
chmod -R a+rX "$SHARE_DIR/runtime" "$SHARE_DIR/std"
install -m 0644 "$SPEC_SRC" "$SHARE_DIR/SPEC.md"
install_editor_support "$EDITOR_ROOT"

say "installed $BIN_DIR/lyn"
say "runtime and std at $SHARE_DIR"
case ":$PATH:" in
    *":$BIN_DIR:"*) ;;
    *) say "add $BIN_DIR to PATH, e.g. export PATH=\"$BIN_DIR:\$PATH\"" ;;
esac

if ! LYN_HOME="$SHARE_DIR" "$BIN_DIR/lyn" doctor; then
    say "installed, but lyn doctor reported a missing host dependency"
fi
