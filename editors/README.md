# Lyn editor support

Lyn ships syntax definitions for terminal and desktop editors. `install.sh`
installs these files under the selected prefix and, when the matching editor is
available, updates the user configuration.

| Editor | Files |
| --- | --- |
| GNU nano | `nano/lyn.nanorc` |
| Vim / Neovim | `vim/syntax/lyn.vim`, `vim/ftdetect/lyn.vim` |
| Sublime Text / bat | `sublime/Lyn.sublime-syntax` |
| VS Code | `vscode/` |
| Freedesktop MIME | `mime/lyn-mime.xml` |

The VS Code extension contributes the `lyn` language, the TextMate grammar, and
a file icon theme that maps `*.lyn` to `assets/logo.svg`.

`install.sh` installs the MIME type as `text/x-lyn` and the scalable icon as
`text-x-lyn.svg` under the selected `share` prefix. Missing optional editors or
desktop utilities are skipped without failing the compiler installation.
