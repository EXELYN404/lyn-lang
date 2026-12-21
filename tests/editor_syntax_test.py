#!/usr/bin/env python3
"""Validate editor syntax assets and the idempotent installer path."""
import json
import os
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

REQUIRED = [
    "editors/nano/lyn.nanorc",
    "editors/vim/syntax/lyn.vim",
    "editors/vim/ftdetect/lyn.vim",
    "editors/sublime/Lyn.sublime-syntax",
    "editors/vscode/package.json",
    "editors/vscode/language-configuration.json",
    "editors/vscode/syntaxes/lyn.tmLanguage.json",
    "editors/vscode/fileicons/lyn-icon-theme.json",
    "editors/vscode/assets/logo.svg",
    "editors/vscode/assets/logo.png",
    "editors/mime/lyn-mime.xml",
    ".gitattributes",
]


def fail(message):
    print("FAIL:", message)
    return False


def validate_static():
    for rel in REQUIRED:
        path = os.path.join(ROOT, rel)
        if not os.path.isfile(path) or os.path.getsize(path) == 0:
            return fail("missing or empty %s" % rel)

    for rel in ("editors/vscode/package.json",
                "editors/vscode/language-configuration.json",
                "editors/vscode/syntaxes/lyn.tmLanguage.json",
                "editors/vscode/fileicons/lyn-icon-theme.json"):
        with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
            json.load(f)

    grammar = json.load(open(os.path.join(ROOT, "editors/vscode/syntaxes/lyn.tmLanguage.json"),
                             encoding="utf-8"))
    if grammar.get("scopeName") != "source.lyn" or "lyn" not in grammar.get("fileTypes", []):
        return fail("VS Code grammar does not declare source.lyn and .lyn")

    manifest = json.load(open(os.path.join(ROOT, "editors/vscode/package.json"),
                              encoding="utf-8"))
    if manifest["contributes"]["languages"][0]["id"] != "lyn":
        return fail("VS Code manifest does not contribute the lyn language")
    if manifest.get("icon") != "assets/logo.png":
        return fail("VS Code manifest does not reference the PNG icon")
    with open(os.path.join(ROOT, "editors/vscode/assets/logo.png"), "rb") as f:
        if f.read(8) != b"\x89PNG\r\n\x1a\n":
            return fail("VS Code icon is not a PNG")
    icon_theme = json.load(open(os.path.join(ROOT, "editors/vscode/fileicons/lyn-icon-theme.json"),
                                encoding="utf-8"))
    if icon_theme["fileExtensions"].get("lyn") != "_lyn":
        return fail("VS Code file icon theme does not map .lyn")

    ET.parse(os.path.join(ROOT, "editors/mime/lyn-mime.xml"))

    with open(os.path.join(ROOT, "editors/nano/lyn.nanorc"), encoding="utf-8") as f:
        nano = f.read()
    for token in ('syntax "lyn"', "requires", "ensures", "invariant", "old",
                  "cstr", "null", "@link", "cimport", "trait", "impl"):
        if token not in nano:
            return fail("nano syntax is missing %s" % token)

    with open(os.path.join(ROOT, "editors/vim/syntax/lyn.vim"), encoding="utf-8") as f:
        vim = f.read()
    for token in ("lynContract", "requires", "ensures", "invariant", "lynString",
                  "cstr", "null", "lynDecorator", "trait", "impl", "dyn"):
        if token not in vim:
            return fail("Vim syntax is missing %s" % token)
    with open(os.path.join(ROOT, "editors/vim/ftdetect/lyn.vim"), encoding="utf-8") as f:
        if "*.lyn" not in f.read():
            return fail("Vim filetype detection does not match *.lyn")

    with open(os.path.join(ROOT, ".gitattributes"), encoding="utf-8") as f:
        attrs = f.read()
    if "*.lyn" not in attrs or "linguist-language=Lyn" not in attrs:
        return fail(".gitattributes does not map *.lyn to Lyn")

    try:
        import yaml
    except ImportError:
        yaml = None
    sublime = os.path.join(ROOT, "editors/sublime/Lyn.sublime-syntax")
    if yaml is not None:
        with open(sublime, encoding="utf-8") as f:
            data = yaml.safe_load(f)
        if data.get("scope") != "source.lyn" or "lyn" not in data.get("file_extensions", []):
            return fail("Sublime syntax metadata is incomplete")
    else:
        with open(sublime, encoding="utf-8") as f:
            text = f.read()
        if not text.startswith("%YAML 1.2") or "contexts:" not in text:
            return fail("Sublime syntax header/contexts are invalid")
        for line in text.splitlines():
            if "\t" in line:
                return fail("Sublime syntax contains a tab")

    return True


def run_installer():
    with tempfile.TemporaryDirectory(prefix="lyn-editor-test-") as tmp:
        home = os.path.join(tmp, "home")
        prefix = os.path.join(tmp, "prefix")
        bin_dir = os.path.join(home, "bin")
        os.makedirs(bin_dir)
        for tool in ("nano", "bat"):
            path = os.path.join(bin_dir, tool)
            with open(path, "w", encoding="utf-8") as f:
                f.write("#!/bin/sh\nexit 0\n")
            os.chmod(path, 0o755)

        env = dict(os.environ)
        env["HOME"] = home
        env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
        env["LYN_PREFIX"] = prefix
        env["PATH"] = bin_dir + os.pathsep + env.get("PATH", "")

        for _ in range(2):
            result = subprocess.run(["sh", "./install.sh"], cwd=ROOT, env=env,
                                    capture_output=True, text=True, timeout=180)
            if result.returncode != 0:
                print(result.stdout)
                print(result.stderr)
                return fail("install.sh failed")

        expected = [
            "bin/lyn",
            "share/lyn/runtime/rt_core.c",
            "share/lyn/std",
            "share/lyn/SPEC.md",
            "share/lyn/editors/vim/syntax/lyn.vim",
            "share/lyn/editors/nano/lyn.nanorc",
            "share/lyn/editors/sublime/Lyn.sublime-syntax",
            "share/lyn/editors/vscode/package.json",
            "share/icons/hicolor/scalable/mimetypes/text-x-lyn.svg",
            "share/mime/packages/lyn-mime.xml",
        ]
        for rel in expected:
            if not os.path.exists(os.path.join(prefix, rel)):
                return fail("installer did not create %s" % rel)

        user_files = [
            ".config/nano/lyn.nanorc",
            ".vim/syntax/lyn.vim",
            ".vim/ftdetect/lyn.vim",
            ".config/nvim/syntax/lyn.vim",
            ".config/nvim/ftdetect/lyn.vim",
            ".config/bat/syntaxes/Lyn.sublime-syntax",
        ]
        for rel in user_files:
            if not os.path.isfile(os.path.join(home, rel)):
                return fail("installer did not create $HOME/%s" % rel)

        with open(os.path.join(home, ".nanorc"), encoding="utf-8") as f:
            includes = [line for line in f if "lyn.nanorc" in line]
        if len(includes) != 1:
            return fail("nano include was not idempotent: %d entries" % len(includes))

        version = subprocess.run([os.path.join(prefix, "bin/lyn"), "version"],
                                 capture_output=True, text=True, timeout=30)
        if "1.3.0" not in version.stdout:
            return fail("installed compiler version is not 1.3.0")

    return True


def main():
    if not validate_static():
        return 1
    if not run_installer():
        return 1
    print("editor syntax ok: nano, vim, neovim, sublime/bat, vscode, mime, icon, installer")
    return 0


if __name__ == "__main__":
    sys.exit(main())
