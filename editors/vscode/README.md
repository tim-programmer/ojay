# Jai (ojay) for Visual Studio Code

Syntax highlighting for Jai, and the ojay language server (`ojay-lsp`, built
with the ojay compilers): errors and warnings as you type, hover, go to
definition, completion, signature help, find references, rename, the outline
of a file, semantic highlighting (procedures, macros, types, parameters,
constants, built-in names) and inlay hints (inferred types, parameter names,
which branch of an `#if` is taken).

**Jai: Show Expansion** opens what the `#insert` or macro call at the cursor
expands to beside the code (hovering over it shows it too). **Jai: Restart
Language Server** restarts `ojay-lsp`, e.g. after rebuilding it.

## Settings

| Setting | Default | |
| --- | --- | --- |
| `ojay.serverPath` | `ojay-lsp` | the language server (on `PATH`, or its full path) |
| `ojay.target` | `x86_64` | the target the code is checked for: `x86_64`, `arm32`, `riscv32` |
| `ojay.mainFiles` | `[]` | the main programs to check (relative to the workspace folder); empty: each open file no other checked program loads |
| `ojay.compilerArgs` | `[]` | compiler options, e.g. `["-I", "modules", "--os", "freertos"]` |

## Building and installing

```sh
cd editors/vscode
npm install
npx vsce package --allow-missing-repository   # -> ojay-jai-0.1.0.vsix
code --install-extension ojay-jai-0.1.0.vsix
```

Or open this folder in VS Code and press F5 to run it in an Extension
Development Host.
