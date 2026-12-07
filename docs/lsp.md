# Language Server (`ojay-lsp`)

`ojay-lsp` is a language server (the Language Server Protocol over standard
input and output) built on the compilers' front end, for editors.

## Features

* **Diagnostics**: Errors and warnings as you type (see
  [Errors](usage.md#errors)). While there are syntax errors, only they are shown
  (the rest is still checked, for hover and definitions). Published diagnostics
  carry the version of the text they are about.
* **Hover**: The type of a variable, a procedure's signature, a constant's
  value, a struct member and the struct it belongs to.
* **Go to definition**: Works across `#load`ed files, modules, struct members,
  and enum members.
* **Document outline**: Top-level declarations, with struct and enum members.
* **Completion**: Offers the names visible at the cursor (the procedure's locals
  declared before it, the file's and its imports' declarations, built-in names,
  keywords), members after `x.` (also `a.b[i].`, through pointers; an enum's
  after `Enum.`, a module's after `Module.`), and directives after `#`. It works
  on what the last check knew, by name, so it also works in a line still being
  typed.
* **Signature help**: Shows the parameters of the procedure (each overload)
  whose call the cursor is in, and which argument it is at. The procedures
  built into the compiler (`print`, `size_of`, `New`, `array_add`, `sqrt`, ...)
  have signatures too, also in their hover.
* **Find references and rename**: Covers every use the checker resolved, in
  every file of the checked programs: declarations, uses, struct members (`p.x`,
  `.{x = 1}`), enum members, and named arguments (`f(a = 1)`). Rename refuses
  names built into the compiler (and those of its embedded modules, such as
  `print`), names that are not identifiers, and a rename while a check is
  running (the positions would be the old text's). It cannot see names in code
  that is not checked: strings made into code (`#insert "..."`, `#code` that is
  never inserted).
* **Templates nothing instantiates**: A polymorphic procedure that nothing
  calls, and a macro that nothing expands, are checked as if they were called
  (in the files the editor shows, not in the shipped modules): their type
  variables are types of their own (`x: $T`), their compile-time parameters
  (`$N`) and a macro's parameters ordinary ones. So hover, definitions,
  completion, references and inlay hints work in them as well. What depends on
  the type (`a + b` for `a: T`) or on a caller (`` `x `` in a macro) is not
  known there, `#run` does not run, and no errors are reported from them (only
  their instances' and expansions' are).
* **Semantic highlighting**: Tells procedures, macros, structs, enums and their
  members, other types, modules, parameters, variables, and constants
  (`readonly`) apart, marks declarations, and marks what is built into the
  compiler or its embedded modules (`defaultLibrary`).
* **Inlay hints**: The type a declaration infers (`x := 3` shows `: s64`; in a
  polymorphic procedure, each instance's: `: s64 | float32`), the parameter a
  literal argument is for (`scale(value: 1.5, factor: 2)`), and whether an `#if`
  is taken (`#if true: CPU == .X64`).
* **Expansions**: Hovering over an `#insert` shows the code it inserted (a
  string, or a Code value, printed from the checked syntax tree; also
  `add_build_string`'s build strings, where they are added), and over a macro's
  call what it expanded to: the macro's parameters declared with the arguments,
  then its body as checked, with the `#insert`s in it replaced by what they
  inserted, and of each `#if` the branch taken. Code expanded more than once
  (in a macro or a polymorphic procedure) shows each different expansion. The
  custom request `ojay/expansion`
  (`{textDocument, position}` → `{title, text}` or `null`) gives the same to
  editors, for a command that shows it as a document.

## Usage and Configuration

```sh
ojay-lsp [--target x86_64|arm32|riscv32] [--main main.jai]... [-- <compiler options>]
```

* **What is checked**: The main programs given (`--main`), else each open file
  that no other checked program `#load`s or imports, as a program. Unsaved
  buffers are used instead of the files on disk. Each check runs the compiler's
  front end (no code is generated, nothing is written, workspaces created by
  `#run` are not compiled) in a child process of its own, so neither a crash nor
  what a `#run` prints can disturb the server; a change while a check runs
  restarts it. Checks start 150 ms after the last change.
* **Target and options**: `--target` picks the compiler whose target the code is
  checked for (its `CPU`, `OS`, and pointer size, for `#if`), and the options
  after `--` are the compiler's (`-I <dir>`, `--os freertos`, `--target
  <triple>`, ...). Editors can pass the same as `initializationOptions`:
  ```json
  {"target": "arm32", "mainFiles": ["main.jai"], "args": ["-I", "modules"]}
  ```
  (relative `mainFiles` are relative to the workspace's root).
* **Positions**: UTF-16 code units, or UTF-8 when the client offers it
  (`positionEncoding`).
* **Debugging and testing**: `ojay-lsp --dump-analysis <file.jai> [<options>]`
  prints what one check gives (files, diagnostics, names and their definitions,
  the outline) as JSON. `tests/lsp/test_lsp.py` is a client that tests the
  server.

## Editor Setup

### Visual Studio Code

`editors/vscode` is a VS Code extension (see
[`editors/vscode/README.md`](../editors/vscode/README.md) for how to build,
test, install and publish it): a TextMate grammar for highlighting without the
server, `ojay-lsp` started for `.jai` files with settings for its target, main
files, and compiler options, and the commands **Jai: Show Expansion** and
**Jai: Restart Language Server**. Its tests (`npm test` there, or
`tests/run_tests.py --filter vscode`) run in an Extension Host of the VS Code
installed, against the `ojay-lsp` built.

### Neovim

```lua
vim.lsp.config("ojay", {
    cmd = { "ojay-lsp", "--target", "arm32" },
    filetypes = { "jai" },
    root_markers = { ".git" },
})
vim.lsp.enable("ojay")
```
