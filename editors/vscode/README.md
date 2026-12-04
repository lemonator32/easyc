# EasyC for Visual Studio Code

Language support for [EasyC](../../README.md) `.ec` files:

- **Highlighting:** keywords, built-in types and functions, `print` format placeholders, escapes (invalid ones are marked), and numbers in every base, including `_` separators.
- **Editing:** comment toggling, bracket matching and auto-closing, and indentation.
- **Problems:** files are checked with `easyc check` as you type, so unsaved changes are checked too. Errors in an imported file are also shown on its `import` line.
- **EasyC: Run File:** runs the saved file with `easyc run` in a terminal.

The extension has no dependencies of its own; it needs the `easyc` tool from this repository's build.

## Install

Until it is published, install it from this directory:

```sh
# link it into VS Code's extensions directory (use %USERPROFILE%\.vscode\extensions on Windows)
ln -s "$PWD/editors/vscode" ~/.vscode/extensions/easyc.easyc-0.1.0
# or package it (needs network access for npx)
cd editors/vscode && npx @vscode/vsce package && code --install-extension easyc-0.1.0.vsix
```

Restart VS Code. Then put `easyc` on `PATH`, or set `easyc.executablePath` to the built tool (for example `build/linux-gcc/bin/easyc`).

## Settings

| Setting | Default | Meaning |
| --- | --- | --- |
| `easyc.executablePath` | `easyc` | the `easyc` tool |
| `easyc.includePaths` | `[]` | import search directories (`-I`), relative to the workspace folder |
| `easyc.defines` | `[]` | constants for scripts, `NAME` or `NAME=VALUE` (`-D`), for example host constants your application declares |
| `easyc.check.on` | `type` | `type`: check while typing; `save`: only on open and save |
| `easyc.check.delayMs` | `300` | the pause after typing before a check |

## How checking works

The extension runs `easyc check --json --name=<file> -` and writes the editor's text to its standard input:
- With `-`, `easyc` reads the source from standard input.
- `--name` names the file in diagnostics and resolves its imports from that file's directory.
- `--json` prints one line: `{"file", "ok", "diagnostics": [{"severity", "file", "line", "col", "endLine", "endCol", "message"}]}`. Positions are 1-based, columns count Unicode code points, and 0 means unknown.

Other editors can use the same command. Without `--json`, `easyc check` prints `file:line:col: error: message`, which most editors' compiler-output parsers already understand.

## Tests

`ctest` runs `test/extension.test.mjs` when Node is installed. The tests run the grammar on every `.ec` file in the repository and check its keyword and builtin lists against the lexer and the type checker. They also drive the checking code against the built `easyc`. They do not start VS Code.
