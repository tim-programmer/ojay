# Building and Installing

## Requirements

* CMake ≥ 3.20
* A C++20 compiler
* LLVM (developed against LLVM 23)
* `clang` (cross-compiles the runtime libraries)
* Target linkers (for linking programs and running tests):
  * x86-64 Linux: `cc` and `ld.lld`
  * AArch64 Linux: `aarch64-linux-gnu-gcc` (and `qemu-aarch64` to execute tests)
  * ARM Cortex-M33: `arm-none-eabi-gcc` (plus OpenOCD for hardware or `qemu-system-arm` for emulation)
  * RISC-V ESP32-C6: `riscv32-esp-elf-gcc` (from ESP-IDF's tools)
  * RISC-V with FPU (`ilp32f` / `ilp32d`): `riscv-none-elf-gcc` (and `qemu-system-riscv32` to execute tests)

## Building and Testing

```sh
cmake -S . -B build -G Ninja
ninja -C build
python3 tests/run_tests.py      # or: ctest --test-dir build
```

The build produces `build/bin/ojay-*`, plus the runtime libraries, shipped on-disk
modules, and board linker scripts in `build/lib/ojay/`.

### Test Runner Options

* **ARM32**: Tests run on an attached FRDM-MCXN947 when one is connected,
  otherwise under `qemu-system-arm` if installed (on `PATH`, in
  `~/.local/xpack/*/bin` or as `$OJAY_QEMU_ARM`), otherwise they are only built
  (`--arm=board|board-flash|board-uart|qemu|qemu-uart|none|skip` to choose;
  `board-flash` programs every test into flash through OpenOCD; `board-uart` and
  `qemu-uart` run them without semihosting, with the console on the UART).
  OpenOCD is needed for the board.
* **RTOS examples**: `examples/rtos` (FreeRTOS and Zephyr) are built too, and
  run on the board when the ARM32 tests are (`--rtos=auto|build|none`; see
  [Running under an RTOS](rtos.md)).
* **AArch64 Linux**: Tests (`ojay-x86_64 --target aarch64-unknown-linux-gnu`)
  link with `aarch64-linux-gnu-gcc` and its glibc and run under `qemu-aarch64`
  in user mode (on `PATH`, or `$OJAY_AARCH64_GCC` / `$OJAY_QEMU_AARCH64`);
  without QEMU they are only linked (`--aarch64=auto|none|skip`).
* **RISC-V ESP32-C6**: Tests run on an attached ESP32-C6
  (`--riscv=board|none|skip`).
* **RISC-V FPU (`ilp32f` / `ilp32d`)**: Tests for the generic RISC-V runtimes
  run under `qemu-system-riscv32 -M virt` and link with `riscv-none-elf-gcc`
  (found on `PATH` or in `~/.local/xpack/*/bin`, e.g. the xPack builds, or given
  as `$OJAY_QEMU_RISCV32` / `$OJAY_RISCV_FPU_GCC`); without QEMU they are only
  linked (`--riscv-fpu=auto|none|skip`).
* **Install test**: `tests/install` is a `find_package(ojay)` project;
  `tests/run_tests.py` installs the build into a temporary prefix and builds and
  runs it there (`--install=auto|none`).

## Installing

```sh
cmake --install build --prefix ~/.local/ojay     # or: cmake -DCMAKE_INSTALL_PREFIX=... ; ninja -C build install
```

The install has the same layout as the build tree, so either can be used as
`<ojay>`, and it can be moved:

| Path                | What it holds |
|---------------------|---------------|
| `bin/ojay-*`        | the compilers (`ojay-x86_64`, `ojay-arm32`, `ojay-riscv`) and language server (`ojay-lsp`) |
| `lib/ojay/`         | runtime libraries (`libojayrt_*.a`), `modules/` (shipped on-disk Linux modules: `Dynamic_Library`, `SDL3`, `GL`, `GLES3`, `EGL`, `Vulkan`, `Wayland`, `X11`, `FreeType`), `boards/` (linker scripts), `rtos/` (the RTOS glue and the Zephyr module), `cmake/ojay.cmake` |
| `lib/cmake/ojay/`   | the CMake package: `find_package(ojay)` |
| `share/ojay/tools/` | `run_mcxn947.py` (with `mcxn947.cfg`), `run_esp32c6.py`, `run_mps2.py`, `regs2jai.py`, `c2jai.py`, `gen_modules.py` |
| `share/doc/ojay/`   | `README.md`, `docs/`, and `LICENSE.md` |

### CMake Integration (`find_package(ojay)`)

A CMake project uses an installed ojay with `find_package(ojay)` (with the
prefix in `CMAKE_PREFIX_PATH`, or `-Dojay_DIR=<ojay>/lib/cmake/ojay`):

```cmake
find_package(ojay 0.1 REQUIRED)
add_executable(app main.c)
ojay_target_jai(app logic.jai ARCH x86_64)            # arm32 (default), riscv, x86_64; OS none|freertos|zephyr
target_link_libraries(app PRIVATE ojay::rt_x86_64_hosted)
```

`ojay_target_jai` compiles the Jai file (rebuilt when it or a file it `#load`s
changes) into an object of the target. Each runtime library is an imported
target `ojay::rt_<name>` (`ojay::rt_arm32_baremetal`, `ojay::rt_arm32_freertos`,
`ojay::rt_riscv32_esp32c6`, ...).

The package also sets `OJAY_PREFIX`, `OJAY_LIB` (`lib/ojay`), `OJAY_MODULES`
(`lib/ojay/modules`), `OJAY_TOOLS`, `OJAY_ARM32`, `OJAY_RISCV`, `OJAY_X86_64`,
and `OJAY_VERSION`. `tests/install` demonstrates this workflow, and the
[examples](examples.md) build against an install with `-DOJAY=<prefix>`.

## Arch Linux Package

`packaging/arch/PKGBUILD` builds the package `ojay-git` from git (the GitHub
repository, or another clone given as `OJAY_GIT_URL`, e.g.
`OJAY_GIT_URL=file://$(git rev-parse --show-toplevel)` for the local
repository's committed state), installs it under `/usr` with the CMake install
above, and runs the host's tests in `check()` (`run_tests.py --arm skip --riscv
skip ...`):

```sh
cd packaging/arch && makepkg -si
```

It depends on LLVM 23's `llvm-libs` (the compilers link its shared library) and
Python (the tools); the cross toolchains, `lld`, OpenOCD, and QEMU are optional
dependencies.
