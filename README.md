# ojay

A compiler and language server for the Jai programming language, written from
publicly available information about the language. It has its own frontend
(lexer, parser, type checker, compile-time interpreter) and uses LLVM as the
backend.

Each target architecture has its own compiler executable, alongside the
language server:

| Executable | Target | Output |
|------------|--------|--------|
| `ojay-x86_64` | x86-64 Linux (AArch64 Linux with `--target aarch64-unknown-linux-gnu`) | ELF object file |
| `ojay-arm32` | ARM Cortex-M33 (ARMv8-M Mainline, FPU), bare metal or FreeRTOS / Zephyr (`--os`) | ELF object file |
| `ojay-riscv` | RISC-V RV32IMAC (ESP32-C6) and generic RV32 with FPU (`ilp32f` / `ilp32d`), bare metal | ELF object file |
| `ojay-lsp` | Language Server Protocol (LSP) server for editors | stdio LSP |

## Quick Start

Requirements: CMake ≥ 3.20, a C++20 compiler, LLVM (developed against 23),
`clang` (cross-compiles the runtimes), and the linker for each target you build
for (`cc` / `ld.lld`, `arm-none-eabi-gcc`, `riscv32-esp-elf-gcc`, etc.).

```sh
cmake -S . -B build -G Ninja
ninja -C build
python3 tests/run_tests.py      # or: ctest --test-dir build
```

The compilers emit object files; link them with the platform's normal linker
against the matching runtime in `build/lib/ojay/` (or `<prefix>/lib/ojay/`
after `cmake --install`):

```sh
build/bin/ojay-x86_64 -O2 hello.jai          # -> hello.o
cc hello.o build/lib/ojay/libojayrt_x86_64_hosted.a -lm -o hello
```

See [Building and Installing](docs/building.md) for test runner options,
installation, `find_package(ojay)`, and the Arch Linux package, and
[Usage and Linking](docs/usage.md) for all compiler flags, linking commands,
and board linker scripts.

## Documentation

| Document | Contents |
|----------|----------|
| [Building and Installing](docs/building.md) | Prerequisites, test runner flags, installation layout, `find_package(ojay)`, Arch Linux package |
| [Usage and Linking](docs/usage.md) | Compiler CLI options, error reporting, linking for Linux/ARM/RISC-V, board linker scripts |
| [Language Support](docs/language.md) | Declarations, types, procedures, lambdas, polymorphism, operator overloading, struct layout, distinct types, inline assembly (`#asm`) |
| [Standard and Built-In Modules](docs/modules.md) | Module lookup, `Basic`, `Math`, `Hash_Table`, `String`, `Random`, `File`, `Thread`, `Console`, `Hardware`, `Compiler`, `Program_Print`, `POSIX` |
| [Linux Graphics, Multimedia & Binding Generation](docs/graphics.md) | Shipped on-disk Linux modules (`Dynamic_Library`, `SDL3`, `GL`, `GLES3`, `EGL`, `Vulkan`, `Wayland`, `X11`, `FreeType`) and `tools/c2jai.py` / `gen_modules.py` |
| [C Interop and ABI](docs/c-interop.md) | `#foreign`, `#c_call`, `#elsewhere`, `#program_export`, C varargs, per-target C ABI lowering, `tools/check_c_abi.py` |
| [Context and Allocators](docs/context-and-allocators.md) | `Context`, `push_context`, `#Context` for C callbacks, `Allocator` / `CAPS`, separate heaps, temporary storage |
| [Runtime Type Information](docs/rtti.md) | `type_info(T)`, `Type_Info_*` structs, notes, overload sets, compile-time RTTI |
| [Compile-Time Execution and Metaprogramming](docs/metaprogramming.md) | `#run`, `#run,host`, `#compiler`, `#no_reset`, `#code`, `#insert`, `#expand` macros, `#modify`, `for_expansion`, `Compiler` AST, message loop, workspaces |
| [Bare-Metal and Embedded Targets](docs/embedded.md) | Bare-metal runtime behaviour, FRDM-MCXN947, ESP32-C6, QEMU MPS2+ AN505, SVD/CMSIS register generator (`tools/regs2jai.py`) |
| [Running under an RTOS](docs/rtos.md) | FreeRTOS and Zephyr integration on Cortex-M33 (`--os freertos`, `--os zephyr`) |
| [Language Server (`ojay-lsp`)](docs/lsp.md) | LSP capabilities, configuration, VS Code extension, Neovim setup |
| [Examples](docs/examples.md) | Building and running desktop, graphics, bare-metal, and RTOS examples |

What is not implemented yet is tracked in [`TODO.md`](TODO.md).

## Repository Layout

```
src/        compiler (lexer, parser, sema, interp, codegen, abi, driver) and ojay-lsp
docs/       detailed documentation
modules/    shipped on-disk Linux modules (Dynamic_Library, SDL3, GL, GLES3, EGL, Vulkan,
            Wayland, X11, FreeType), staged to lib/ojay/modules/
runtime/    C runtime (printing, allocation, startup), board linker scripts, rtos/ glue
            and Zephyr module, cmake/ojay.cmake
tools/      board runners (MCX N947, ESP32-C6, QEMU mps2-an505), SVD/CMSIS converter
            (regs2jai.py), C header binding generator (c2jai.py, gen_modules.py),
            C ABI checker (check_c_abi.py)
packaging/  arch/PKGBUILD (Arch Linux package)
editors/    vscode/ (VS Code extension: grammar + ojay-lsp client)
tests/      run tests, error tests, regs2jai/c2jai generator tests, install/ and lsp/ tests
cmake/      ojayConfig.cmake (find_package(ojay))
examples/   desktop, graphics, bare-metal, and RTOS example programs
```

Licensed under the Apache License 2.0; see [`LICENSE.md`](LICENSE.md).
