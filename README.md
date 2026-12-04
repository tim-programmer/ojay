# ojay

A compiler for the Jai programming language, written from publicly available
information about the language. It has its own frontend (lexer, parser, type
checker) and uses LLVM as the backend.

Each target architecture has its own compiler executable:

| Executable    | Target                                   | Output          |
|---------------|------------------------------------------|-----------------|
| `ojay-x86_64` | x86-64 Linux (AArch64 Linux with `--target aarch64-unknown-linux-gnu`) | ELF object file |
| `ojay-arm32`  | ARM Cortex-M33 (ARMv8-M Mainline, FPU), bare metal, or under FreeRTOS / Zephyr (`--os`) | ELF object file |
| `ojay-riscv`  | RISC-V RV32IMAC (ESP32-C6), bare metal   | ELF object file |

## Building

Requirements: CMake ≥ 3.20, a C++20 compiler, LLVM (developed against 23), and
`clang` (cross-compiles the runtime). Linking programs (and the tests) needs
`cc` and `ld.lld` for x86-64, `arm-none-eabi-gcc` for ARM, and
`riscv32-esp-elf-gcc` (from ESP-IDF's tools) for RISC-V.

```sh
cmake -S . -B build -G Ninja
ninja -C build
python3 tests/run_tests.py      # or: ctest --test-dir build
```

ARM32 tests run on an attached FRDM-MCXN947 when one is connected, otherwise
under `qemu-system-arm` if installed (on `PATH`, in `~/.local/xpack/*/bin` or
as `$OJAY_QEMU_ARM`), otherwise they are only built
(`--arm=board|board-flash|board-uart|qemu|qemu-uart|none|skip` to choose;
`board-flash` programs every test into flash, through OpenOCD; `board-uart`
and `qemu-uart` run them without semihosting, with the console on the UART).
OpenOCD is needed for the board.
The RTOS examples (`examples/rtos`, FreeRTOS and Zephyr) are built too, and
run on the board when the ARM32 tests are (`--rtos=auto|build|none`; see
*Running under an RTOS*).
AArch64 Linux tests (`ojay-x86_64 --target aarch64-unknown-linux-gnu`) link
with `aarch64-linux-gnu-gcc` and its glibc and run under `qemu-aarch64` in
user mode (on `PATH`, or `$OJAY_AARCH64_GCC` / `$OJAY_QEMU_AARCH64`); without
QEMU they are only linked (`--aarch64=auto|none|skip`).
RISC-V tests run on an attached ESP32-C6 (`--riscv=board|none|skip`). The
RISC-V ilp32f / ilp32d tests (the generic RISC-V runtimes) run under
`qemu-system-riscv32 -M virt` and link with `riscv-none-elf-gcc` (found on
`PATH` or in `~/.local/xpack/*/bin`, e.g. the xPack builds, or given as
`$OJAY_QEMU_RISCV32` / `$OJAY_RISCV_FPU_GCC`); without QEMU they are only
linked (`--riscv-fpu=auto|none|skip`).

The build produces `build/bin/ojay-*`, plus the runtime libraries and board
linker scripts in `build/lib/ojay/`.

### Installing

```sh
cmake --install build --prefix ~/.local/ojay     # or: cmake -DCMAKE_INSTALL_PREFIX=... ; ninja -C build install
```

The install has the same layout as the build tree, so either can be used as
`<ojay>` below, and it can be moved:

| Path                  | What it holds |
|-----------------------|---------------|
| `bin/ojay-*`          | the compilers |
| `lib/ojay/`           | the runtime libraries (`libojayrt_*.a`), `modules/` (shipped on-disk Linux modules: `Dynamic_Library`, `SDL3`, `GL`, `GLES3`, `EGL`, `Vulkan`, `Wayland`, `X11`, `FreeType`), `boards/` (linker scripts), `rtos/` (the RTOS glue and the Zephyr module), `cmake/ojay.cmake` |
| `lib/cmake/ojay/`     | the CMake package: `find_package(ojay)` |
| `share/ojay/tools/`   | `run_mcxn947.py` (with `mcxn947.cfg`), `run_esp32c6.py`, `run_mps2.py`, `regs2jai.py`, `c2jai.py`, `gen_modules.py` |
| `share/doc/ojay/`     | this README and the licence |

A CMake project uses it with `find_package(ojay)` (the prefix in
`CMAKE_PREFIX_PATH`, or `-Dojay_DIR=<ojay>/lib/cmake/ojay`):

```cmake
find_package(ojay 0.1 REQUIRED)
add_executable(app main.c)
ojay_target_jai(app logic.jai ARCH x86_64)            # arm32 (default), riscv, x86_64; OS none|freertos|zephyr
target_link_libraries(app PRIVATE ojay::rt_x86_64_hosted)
```

`ojay_target_jai` compiles the Jai file (rebuilt when it or a file it
`#load`s changes) into an object of the target. Each runtime library is an
imported target `ojay::rt_<name>` (`ojay::rt_arm32_baremetal`,
`ojay::rt_arm32_freertos`, `ojay::rt_riscv32_esp32c6`, ...). The package also
sets `OJAY_PREFIX`, `OJAY_LIB` (`lib/ojay`), `OJAY_MODULES` (`lib/ojay/modules`), `OJAY_TOOLS`, `OJAY_ARM32`,
`OJAY_RISCV`, `OJAY_X86_64` and `OJAY_VERSION`. `tests/install` is such a
project; `tests/run_tests.py` installs the build into a temporary prefix
and builds and runs it there (`--install=auto|none`). The examples build
against an install with `-DOJAY=<prefix>`.

### Arch Linux package

`packaging/arch/PKGBUILD` builds the package `ojay-git` from git (the
GitHub repository, or another clone given as `OJAY_GIT_URL`, e.g.
`OJAY_GIT_URL=file://$(git rev-parse --show-toplevel)` for this one's
committed state), installs it under `/usr` with the CMake install above
and runs the host's tests in `check()` (`run_tests.py --arm skip --riscv
skip ...`):

```sh
cd packaging/arch && makepkg -si
```

It depends on LLVM 23's `llvm-libs` (the compilers link its shared
library) and Python (the tools); the cross toolchains, `lld`, OpenOCD and
QEMU are optional dependencies.

## Usage

The compilers only compile: each run turns one Jai program (plus whatever it
`#load`s / `#import`s) into one object file. Linking is done with the
platform's normal linker against the ojay runtime library, and flashing or
running the result is left to the usual tools.

```sh
build/bin/ojay-x86_64 -O2 hello.jai          # -> hello.o
build/bin/ojay-arm32  -O2 hello.jai -o hello.arm32.o
build/bin/ojay-riscv  -O2 hello.jai -o hello.riscv.o
```

Options: `-o`, `-c` (object, the default), `-S` (assembly), `--emit-llvm`,
`-O0..-O3`, `--target`, `--cpu`, `--features`, `--abi`, `--pic`/`--no-pic`, `-I`,
`--no-bounds-check`, `--os none|freertos|zephyr` (bare-metal targets: the RTOS
the program runs under; see *Running under an RTOS*). See `--help`. If the program defines `main`, the object
also defines the C entry point `main`; otherwise it is a library object.
`#system_library` dependencies are recorded in the object's `.deplibs`
section, which `ld.lld` honors; with other linkers pass them as `-l` options.

Errors: the compiler reports every error it finds, in order of place, up to
100, and writes no output. The parser skips a statement that does not parse
(to its `;`, or the `}` closing a block it opened) and reads on; after syntax
errors nothing is checked. The checker goes on with the next statement,
declaration or procedure after an error. What failed is not reported again
where it is used: a declaration that failed (a variable, constant, procedure,
or a struct whose layout failed) is dropped silently from the statements that
use it, an error in a macro or polymorphic procedure is reported once, and
code with errors is never run by `#run`.

### Linking

`build/lib/ojay/` (or `<prefix>/lib/ojay/` after `ninja install`) holds the
runtime libraries and the board linker scripts. `examples/CMakeLists.txt`
shows the complete flow for every board (see *Examples*).

x86-64 Linux, with libc:

```sh
cc hello.o $OJAY/lib/ojay/libojayrt_x86_64_hosted.a -lm -o hello
```

AArch64 Linux, with libc (`ojay-x86_64 --target aarch64-unknown-linux-gnu`; any
AArch64 GCC with glibc links it, and `qemu-aarch64 -L <sysroot>` runs it on
another machine):

```sh
build/bin/ojay-x86_64 --target aarch64-unknown-linux-gnu -O2 hello.jai -o hello.a64.o
aarch64-linux-gnu-gcc hello.a64.o $OJAY/lib/ojay/libojayrt_aarch64_hosted.a -lm -o hello-a64
qemu-aarch64 -L /usr/aarch64-linux-gnu ./hello-a64
```

A `--target` of another architecture uses that architecture's generic CPU
unless `--cpu` / `--features` are given. `#asm` has no AArch64 support yet.

x86-64 Linux, static without libc (compile with `--no-pic`):

```sh
ld.lld -static --gc-sections hello.o $OJAY/lib/ojay/libojayrt_x86_64_freestanding.a -o hello
```

ARM Cortex-M33 (`arm-none-eabi-gcc` supplies libgcc, which handles 64-bit
division and `float64`, and newlib's libm):

```sh
arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
    -nostdlib -nostartfiles -Wl,--gc-sections \
    -L$OJAY/lib/ojay/boards -T mcxn947-flash.ld \
    hello.arm32.o $OJAY/lib/ojay/libojayrt_arm32_baremetal.a \
    -Wl,--start-group -lm -lc_nano -lgcc -Wl,--end-group -o hello.elf
```

RISC-V ESP32-C6 (`riscv32-esp-elf-gcc` supplies libgcc, which handles
floating point and 64-bit division, and newlib's libm):

```sh
riscv32-esp-elf-gcc -march=rv32imac_zicsr_zifencei -mabi=ilp32 \
    -nostdlib -nostartfiles -Wl,--gc-sections \
    -L$OJAY/lib/ojay/boards -T esp32c6.ld \
    hello.riscv.o $OJAY/lib/ojay/libojayrt_riscv32_esp32c6.a \
    -Wl,--start-group -lm -lc_nano -lgcc -Wl,--end-group -o hello-esp32c6.elf
```

RISC-V with an FPU, ilp32f or ilp32d (the generic RISC-V runtimes, e.g. on
QEMU's `virt` board; any RISC-V GCC with matching multilibs, such as xPack's
`riscv-none-elf-gcc`, supplies libgcc and newlib):

```sh
build/bin/ojay-riscv -O2 --features +m,+a,+c,+f --abi ilp32f hello.jai -o hello.rv32f.o
riscv-none-elf-gcc -march=rv32imafc_zicsr_zifencei -mabi=ilp32f \
    -nostdlib -nostartfiles -Wl,--gc-sections \
    -L$OJAY/lib/ojay/boards -T qemu-virt-riscv32.ld \
    hello.rv32f.o $OJAY/lib/ojay/libojayrt_riscv32_ilp32f.a \
    -Wl,--start-group -lm -lc_nano -lgcc -Wl,--end-group -o hello-rv32f.elf
qemu-system-riscv32 -M virt -bios none -nographic -monitor none -serial none \
    -semihosting-config enable=on,target=native,arg=hello -kernel hello-rv32f.elf
```

ARM Cortex-M33 under FreeRTOS or Zephyr: compile with `--os freertos` /
`--os zephyr` and link the object into the RTOS application with
`libojayrt_arm32_freertos.a` / `libojayrt_arm32_zephyr.a` and the RTOS glue
(see *Running under an RTOS*).

For ilp32d: `--features +m,+a,+c,+f,+d --abi ilp32d`, `-march=rv32imafdc_zicsr_zifencei
-mabi=ilp32d` and `libojayrt_riscv32_ilp32d.a`. Mixing objects of different
float ABIs is a link error (the libraries' ELF flags say single- or
double-float ABI).

Board linker scripts in `runtime/boards/`:

| Script              | Layout                                                        |
|---------------------|---------------------------------------------------------------|
| `mcxn947-flash.ld`  | NXP MCX N947 core 0: code in flash at 0x0, data in SRAM        |
| `mcxn947-ram.ld`    | MCX N947: everything in SRAM, for loading with a debugger      |
| `mps2-an505.ld`     | Arm MPS2+ AN505 (Cortex-M33), e.g. `qemu-system-arm -M mps2-an505`, console through semihosting |
| `mps2-an505-uart.ld` | The same with the console on UART0 (QEMU: `-serial stdio`)   |
| `esp32c6.ld`        | ESP32-C6 HP core: code and data in SRAM (0x40800000-0x40860000), for loading with a debugger |
| `esp32c6-app.ld`    | ESP32-C6: the same, plus what the ESP-IDF bootloader needs to boot it from flash |
| `qemu-virt-riscv32.ld` | QEMU `virt` (`qemu-system-riscv32 -M virt -bios none`): code and data in DRAM at 0x80000000, for the ilp32f / ilp32d runtimes |

A custom board script defines the `CODE` and `RAM` memory regions and
`STACK_SIZE`, then does `INCLUDE cortexm-sections.ld` (ARM) or
`INCLUDE riscv-sections.ld` (RISC-V). A Cortex-M script also gives the core
clock as `__ojay_core_clock_hz = <Hz>;` (SysTick counts it for the Thread
module's clock; 48 MHz when it is missing).

ESP32-C6 programs run entirely from SRAM. To boot one from flash with the
ESP-IDF second-stage bootloader already on the chip, link with
`esp32c6-app.ld`, convert and write it to the application partition:

```sh
esptool --chip esp32c6 elf2image --output hello-app.bin hello-esp32c6-app.elf
esptool --chip esp32c6 write-flash 0x10000 hello-app.bin
```

The ESP-IDF v6 bootloader requires an application descriptor
(`esp_app_desc_t`) at the start of the first segment and exactly two
flash-mapped segments; the runtime and `esp32c6-app.ld` provide both (the
code itself never runs from flash). Output then appears on the chip's USB
Serial/JTAG port.

### Bare-metal runtime behaviour

* The runtime provides the vector table and reset handler (FPU enable,
  `.data` copy, `.bss` clear, then `main`). On the MCX N947 (its board
  scripts define `__ojay_board_mcxn947`) the reset handler first turns the
  SRAM's ECC off, as NXP's startup code does: with it on, part of the SRAM
  holds the ECC bits of the rest, so a program using all 256 KB saw writes
  to one place change another.
* Cortex-M33 stack limits: the reset handler sets MSPLIM to the bottom of
  the main stack, and the Thread module sets it to each thread's, so a stack
  overflow faults ("stack overflow" on stderr, exit status 134) instead of
  overwriting the heap. The RISC-V runtime has no such check for the main
  stack.
* The heap is the RAM between `.bss` and the stack (`STACK_SIZE` in the
  board script); on the MCX N947 RAM image that is about 110 KB. `free` and
  `realloc` give memory back: the allocator keeps free blocks in
  power-of-two size classes with boundary tags (a request searches its own
  class first fit, then takes any block of a larger class, so it never
  walks past many small free blocks). Freed blocks are merged with free
  neighbours immediately, `realloc` grows into a free successor or shrinks
  in place, and blocks are 8-byte aligned with 8 bytes of overhead each (16
  and 16 on 64-bit). The freestanding x86-64 runtime uses the same allocator over
  `mmap`ed chunks; hosted Linux uses libc's `malloc`. Separate heaps
  (`CREATE_HEAP`, see *The context and allocators*) are further instances
  of this allocator on every platform, hosted Linux included.
* Running out of memory stops the program with exit status 1 and a message
  on stderr giving the request and the heap's state (size, free bytes,
  largest free block). Freeing a pointer that is not an allocated block
  (a double free, a pointer not from the heap) stops it too.
* Cortex-M console: `print` and the exit status go through **semihosting**
  when a debugger handles it, otherwise to the board's **console**:
  * The MCX N947 board scripts select LPUART4 (FLEXCOMM4, P1_9 TX / P1_8 RX,
    115200 8N1), which the FRDM-MCXN947's MCU-Link presents as its virtual
    COM port (e.g. `/dev/serial/by-id/usb-NXP_Semiconductors_MCU-LINK_...-if02`).
    `\n` is sent as CR LF. A custom board script selects it with
    `__ojay_console_mcxn947 = 1;`.
  * `mps2-an505-uart.ld` selects the MPS2+ AN505's UART0 (an Arm CMSDK APB
    UART at its secure alias 0x50200000, 115200 baud from the 20 MHz
    peripheral clock, receive interrupt IRQ 32), which QEMU's `mps2-an505`
    connects to its first `-serial`; a custom board script selects it with
    `__ojay_console_mps2 = 1;`. Everything below applies to it as to the MCX
    N947's UART. (`mps2-an505.ld` has no console: it uses semihosting, which
    QEMU provides without a debugger.)
  * A program can provide its own console by defining
    `__ojay_console_write(data: *u8, count: s64)`, for example
    `console :: (data: *u8, count: s64) #c_call #program_export "__ojay_console_write" { ... }`.
    It replaces the built-in UART.
  * Stdout and stderr share the UART, and stderr is marked: what goes to
    stderr is wrapped in the ANSI escapes `ESC[31m` ... `ESC[39m`, so a
    terminal shows it in red and `tools/run_mcxn947.py --uart` splits it
    back into its own stderr (other escapes a program prints stay in
    stdout). The default color is restored before the program exits. A
    custom board script that defines `__ojay_console_plain = 1;` sends both
    streams unmarked. A program's own console gets both streams through
    `__ojay_console_write`, unless it also defines
    `__ojay_console_write_error(data: *u8, count: s64)` for stderr. Without
    semihosting the program ends in a `wfi` loop at the global label
    `__ojay_exited`, with r0 = 0xE417C0DE and r1 = its exit status, where a
    debugger can read them.
  * Console input (the Console module) comes from the UART's receiver, or
    from the program's `__ojay_console_read(data: *u8, count: s64) -> s64`
    when it defines one. The UART's receive interrupt (LP_FLEXCOMM4, IRQ
    39, or the AN505's UART0 RX, IRQ 32; enabled when the UART is set up at
    startup) moves every byte into a
    512-byte ring buffer as it arrives, so input that comes while the
    program is busy is kept (beyond 512 unread bytes the newest are
    dropped); a read sleeps (`wfi`) until there is some. A terminal's Enter
    (CR or CR LF) arrives as `\n`, and Ctrl-D ends the input (reads then
    return 0).
  * The runtime's vector table holds the core exceptions and the device
    interrupts up to IRQ 39 (those it does not use go to a handler that
    reports an unexpected interrupt); the reset handler points VTOR at it.
* Cortex-M semihosting: a semihosting call halts the core whenever halting
  debug is enabled (DHCSR.C_DEBUGEN), even when the debugger that enabled it
  has gone, and that bit survives resets until a power cycle (LinkServer
  leaves it set). So on a board with a console the runtime only uses
  semihosting when the debugger announces itself by starting the program at
  `Reset_Handler` with r0 = 0x5E41D0B6 and r1 = its complement
  (`tools/run_mcxn947.py` does). Other debuggers (LinkServer, J-Link, pyOCD)
  show the output on the console instead, and a program started by a reset
  never halts in a semihosting call. On a board script without a console
  (and on QEMU, `mps2-an505.ld`) semihosting is used whenever C_DEBUGEN is
  set; with no debugger output is dropped.
* Faults print the fault type and CFSR/HFSR (ARM) or mcause/mepc/mtval
  (RISC-V), then exit with status 134.
* ESP32-C6: startup turns off the watchdogs (timer groups, RTC and super
  watchdog). Semihosting goes to the debugger's stdout/stderr; when no
  debugger is attached the semihosting trap is caught and output goes to the
  chip's USB Serial/JTAG port (e.g. `/dev/ttyACM0`) instead, and console
  input comes from it too (as on the MCX N947's UART: CR becomes `\n`,
  Ctrl-D ends the input).
* Generic RISC-V (`libojayrt_riscv32_ilp32f.a`, `libojayrt_riscv32_ilp32d.a`,
  for cores with an FPU): startup turns the FPU on (`mstatus.FS`, `fcsr`
  cleared), sets up the trap handler (faults are reported as on the
  ESP32-C6), and the threads' switches save the FP registers and `fcsr`.
  Semihosting carries the console (`:tt`), the arguments and the exit
  status, as under QEMU with `-semihosting-config enable=on`; without a
  debugger output goes to the program's `__ojay_console_write` (and stderr
  to `__ojay_console_write_error`) and input comes from its
  `__ojay_console_read`, if it defines them. These libraries have no
  chip-specific code (no watchdogs, no UART driver).

### Running on an ESP32-C6

`tools/run_esp32c6.py hello-esp32c6.elf` loads the image into SRAM through
the chip's built-in USB-JTAG with Espressif's OpenOCD (newest
`~/.espressif/tools/openocd-esp32`, or `$OJAY_ESP_OPENOCD`), runs it, forwards
its output and returns its exit status. Flash is not touched. With several
boards attached, pick one with `--usb-location <bus-port>` (see `lsusb -t`).
Espressif's OpenOCD does not map the `:tt` semihosting console, so the
runtime writes to the debugger's stdout/stderr handles (1 and 2) directly.

### Running on an FRDM-MCXN947

These are development tools, separate from the compiler:

* `tools/run_mcxn947.py image.elf` runs an image through the board's
  MCU-Link, forwarding its output and returning its exit status. RAM images
  (`mcxn947-ram.ld`) are loaded with OpenOCD (`tools/mcxn947.cfg`) without
  touching flash. Flash images need `--flash`: they are programmed through
  OpenOCD, then started from their reset vector under it (images linked at
  the flash's secure alias, 0x10000000 up, as Zephyr links them, are
  programmed at the same flash). OpenOCD 0.12 has
  no MCX N flash driver, so `tools/mcxn947.cfg` calls the chip's ROM flash
  API (`mcxn947_flash_write file.bin address`: `flash_init`, `flash_erase`
  of the 8 KB sectors, `flash_program` in 64 KB chunks staged in SRAM, then
  `verify_image`), with the core halted and a BKPT in SRAM as the return
  address; the runner builds the binary from the ELF's load segments and
  resets the chip afterwards. `--linkserver` programs with NXP LinkServer
  instead (`/opt/linkserver/LinkServer`, or set `OJAY_LINKSERVER`).
  `--program-only` programs the image and resets the board, which then runs
  it on its own (output on the virtual COM port). `--uart` starts the program
  without announcing semihosting, reads its output from the virtual COM port
  (`--vcom` to choose the device) and its exit status from r0/r1, i.e. runs
  it as it runs without a debugger; what the program writes to stderr
  (marked on the UART, see above) goes to the runner's stderr. The
  runner's standard input is sent to the UART once the program has printed
  something, a byte a millisecond, followed by Ctrl-D.
  With semihosting the program's console input is OpenOCD's standard input.
  `tests/run_tests.py --arm=board-uart`
  runs the tests that way (those that need semihosting skip that
  configuration with `// SKIP: uart`).
* OpenOCD runs in a new temporary directory (or `--dir`): a program's
  semihosting file calls (the File module) work there.
* The core's debug port only appears after a session is opened through NXP's
  Debug Mailbox; `tools/mcxn947.cfg` does this (it resets the chip).
* A real cold boot from flash: `tools/run_mcxn947.py --program-only
  hello.elf`, or `LinkServer flash MCXN947:FRDM-MCXN947 load hello.elf`; the
  program then prints on the virtual COM port.

### Running under QEMU (MPS2+ AN505)

Images linked with `mps2-an505.ld` run under `qemu-system-arm -M mps2-an505
-nographic -semihosting-config enable=on,target=native -kernel image.elf`
(arguments as `,arg=...` in the semihosting options); QEMU's semihosting
carries the console, the arguments, files and the exit status.

Images linked with `mps2-an505-uart.ld` run as on the board without a
debugger: `tools/run_mps2.py image.elf` starts QEMU with UART0 on its pipes,
sends its own standard input to the UART (then Ctrl-D), writes the program's
output to stdout and what it marked as stderr to stderr, and returns the
exit status, which it reads through QEMU's gdbstub (a breakpoint at
`__ojay_exited`, then r0/r1). `tests/run_tests.py --arm=qemu-uart` runs the
tests that way. QEMU is `qemu-system-arm` on `PATH`, in
`~/.local/xpack/*/bin` (xPack QEMU Arm) or `$OJAY_QEMU_ARM`.

### Running under an RTOS (FreeRTOS, Zephyr)

Jai code can be part of a FreeRTOS or Zephyr application on a Cortex-M33
(verified on the FRDM-MCXN947; `examples/rtos` has one of each). The code is
compiled with `ojay-arm32 --os freertos` or `--os zephyr`, which sets `OS`
(`.FREERTOS`, `.ZEPHYR`) and the context's lowering, and the object is linked
into the C application with the RTOS runtime and the RTOS glue:

| From `lib/ojay/`              | What it is |
|-------------------------------|------------|
| `libojayrt_arm32_freertos.a`, `libojayrt_arm32_zephyr.a` | the Cortex-M runtime without the startup code: no vector table, reset or fault handlers, PendSV / SysTick, `memcpy` and friends (the RTOS and its C library have them; weak `__aeabi_mem*` over the C library's are there for C libraries that lack them) |
| `rtos/ojay_rtos.h`            | what the runtime and the Thread module need from the RTOS: heap, scheduler lock, clock, sleep, tasks, mutexes, semaphores (and a console) |
| `rtos/freertos/ojay_freertos.c`, `ojay_freertos.h` | that over FreeRTOS: compile the `.c` with the application, include the `.h` at the end of `FreeRTOSConfig.h` |
| `rtos/zephyr/`                | a Zephyr module (`EXTRA_ZEPHYR_MODULES`, `CONFIG_OJAY=y`) holding that over Zephyr: it links the runtime, turns on what the Jai code needs and defines `ojay_target_jai` |
| `cmake/ojay.cmake`            | `ojay_target_jai(<target> <file.jai> [ARCH ...] [OS ...] [OPTIONS ...])` and the runtimes as `ojay::rt_<name>` (also through `find_package(ojay)`, see *Installing*) |

A FreeRTOS application (`examples/rtos/freertos/CMakeLists.txt`):

```cmake
include(<ojay>/lib/ojay/cmake/ojay.cmake)
add_executable(app startup.c main.c ${OJAY_LIB}/rtos/freertos/ojay_freertos.c)
ojay_target_jai(app app.jai OS freertos)
target_link_libraries(app PRIVATE freertos_kernel freertos_config ojay::rt_arm32_freertos m)
```

```c
/* FreeRTOSConfig.h */
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 1   /* the Jai context's */
#include "ojay_freertos.h"                          /* the task-switch hooks */
```

A Zephyr application (`examples/rtos/zephyr`):

```cmake
list(APPEND EXTRA_ZEPHYR_MODULES <ojay>/lib/ojay/rtos/zephyr)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(app)
target_sources(app PRIVATE src/main.c)
ojay_target_jai(app app.jai)                 # (--os zephyr)
```

```
# prj.conf
CONFIG_OJAY=y
CONFIG_FPU=y
CONFIG_FP_HARDABI=y      # ojay-arm32 objects use the hard-float ABI
```

With `ZEPHYR_TOOLCHAIN_VARIANT=cross-compile` (e.g. the system's
`arm-none-eabi-gcc` instead of the Zephyr SDK) Zephyr also needs
`CONFIG_TOOLCHAIN_CROSS_COMPILE_SUPPORTS_THREAD_LOCAL_STORAGE=y`.

How the pieces work:

* The context: under an RTOS every task may run Jai code, so each has its own
  current context, whether or not the program imports Thread. On Zephyr the
  context pointer `__ojay_context` is a thread-local variable
  (`CONFIG_THREAD_LOCAL_STORAGE`, which `CONFIG_OJAY` selects; the code
  reads it through `__aeabi_read_tp`). On FreeRTOS it is a global that the
  task-switch trace hooks (`traceTASK_SWITCHED_OUT` / `_IN`, defined by
  `ojay_freertos.h`) save into the outgoing task's thread-local storage
  pointer and load from the incoming one's (`OJAY_FREERTOS_TLS_INDEX`,
  default 0); a task that has none yet starts with the default context
  (`__ojay_default_context`). A `#c_call` procedure called from C still has
  no context of its own: it pushes one that Jai code saved, as on any target
  (`push_context saved { ... }`), and that push stays in its task.
* The heap: the default allocator is the RTOS's heap (`pvPortMalloc` /
  `k_malloc`, which are thread-safe; each block has an 8-byte header with
  its size, for `realloc`). Running out of memory stops the program, as on
  bare metal. Separate heaps (`CREATE_HEAP`) take their chunks from it. The
  Zephyr module makes the system heap at least `CONFIG_OJAY_HEAP_SIZE` bytes
  (default 32 KB).
* What the runtime must not have interrupted (its heap bookkeeping, a line
  of `print` output) runs under the RTOS's scheduler lock (`vTaskSuspendAll`,
  `k_sched_lock`; nothing in an interrupt handler or before FreeRTOS's
  scheduler starts).
* The console: on FreeRTOS the runtime's own, chosen by the linker script as
  on bare metal (on the FRDM-MCXN947 `__ojay_console_mcxn947 = 1;`: LPUART4,
  the MCU-Link's virtual COM port; console input needs the application's
  vector table to send IRQ 39 to `__ojay_mcx_uart_irq`), or the program's
  `__ojay_console_write`. On Zephyr it is Zephyr's console UART
  (`zephyr,console`, polled), shared with `printk`. Stderr is marked as on
  bare metal. A read waits by sleeping in the RTOS (the other tasks run).
  There is no semihosting (so no File module).
* `exit` stops the whole program: interrupts off, then the `__ojay_exited`
  loop with r0 = 0xE417C0DE and r1 = the status, as on bare metal without a
  debugger (`tools/run_mcxn947.py --uart` reads the status from there).
* The Thread module: a thread is an RTOS task (FreeRTOS: `xTaskCreate`;
  Zephyr: `k_thread_create`, its stack from `k_thread_stack_alloc`) with
  `stack_size` bytes of stack, at the priority of the task that starts it.
  `Mutex` and `Semaphore` are the RTOS's, and the waits block in the RTOS
  with their timeouts in its ticks. The RTOS schedules the threads, so they
  are preemptive; `thread_set_time_slice(ms)` sets Zephyr's time slice
  (`CONFIG_TIMESLICING`) and does nothing on FreeRTOS, which slices
  equal priorities at every tick (`configUSE_TIME_SLICING`).
* Jai's `main` may be the application's (Zephyr calls `main` in its main
  thread; on FreeRTOS `main` starts the scheduler), or the C side keeps
  `main` and calls `#program_export` procedures. Jai calls the RTOS's
  functions with `#foreign` (`xTaskCreate`, `vTaskDelay`, Zephyr's `printk`);
  Zephyr's API that is C macros or inline functions (devicetree, GPIO,
  `k_msleep`) goes through a C function.
* FreeRTOS needs `configSUPPORT_DYNAMIC_ALLOCATION`, `configUSE_MUTEXES`,
  `configUSE_COUNTING_SEMAPHORES`, `INCLUDE_xTaskGetSchedulerState`,
  `INCLUDE_uxTaskPriorityGet` and `INCLUDE_vTaskDelete`; the glue checks
  those it can.
* A port to another RTOS implements `rtos/ojay_rtos.h`.

### Register definitions from SVD files and CMSIS headers

`tools/regs2jai.py` turns a CMSIS-SVD file or a CMSIS device header into a
Jai file to `#load`, following the CMSIS naming conventions so C code ports
over directly:

```sh
tools/regs2jai.py esp32c6.svd -o esp32c6.jai
tools/regs2jai.py MCXN947_cm33_core0.h -o mcxn947.jai -- \
    --target=arm-none-eabi -mcpu=cortex-m33 -DCPU_MCXN947VDF_cm33_core0 \
    -I CMSIS/Core/Include -I devices/MCXN/periph -I devices/MCXN/MCXN947
```

```jai
#load "mcxn947.jai";   // imports "Hardware" for volatile_load / volatile_store

volatile_store(*SYSCON0.AHBCLKCTRLSET[0], SYSCON_AHBCLKCTRL0_GPIO0(1));
volatile_store(*PORT0.PCR[10], PORT_PCR_MUX(0));
volatile_store(*GPIO0.PTOR, 1 << 10);
version := (volatile_load(*PORT0.VERID) & PORT_VERID_MAJOR_MASK) >> PORT_VERID_MAJOR_SHIFT;
```

Each register block becomes a struct (`GPIO_Type`, with a `#assert` on its
size); each peripheral gets `<NAME>_BASE` and a constant pointer `<NAME>`;
register fields get `_MASK` and `_SHIFT` constants and a helper procedure
like the C macro (`PORT_PCR_MUX(x)`).

* SVD: registers are placed at their offsets. Gaps become `_reserved` byte
  arrays, registers sharing an address become anonymous unions, and register
  and cluster arrays become Jai arrays. Peripherals with the same layout
  share a struct. Enumerated field values become constants
  (`<TYPE>_<REG>_<FIELD>_<VALUE>`) unless `--no-enums` is given. Interrupts
  become `<NAME>_IRQn` constants.
* Headers: the header goes through the C preprocessor (`clang -E`, or
  `--cc`). Compiler options after `--` select the target and the `#if`
  branches, as in a C build. The tool translates struct typedefs, enums,
  integer `#define`s, peripheral pointer `#define`s, and `NAME(x)` field
  macros. It skips what has no Jai equivalent, such as bitfield structs
  (the CMSIS core's `APSR_Type` and similar), inline functions, and macros
  that are not constants. Declarations from system headers are dropped;
  `--include` / `--exclude` (path regexes) choose the files.

It prints a warning for anything it has to skip or rename, such as duplicate
names in the source.

## Language server

`ojay-lsp` is a language server (the Language Server Protocol over standard
input and output) on the compilers' front end, for editors: errors and warnings
as you type, hover (the type of a variable, a procedure's signature, a
constant's value, a struct member and the struct it belongs to), go to
definition (also into modules, `#load`ed files and struct members and enum
members), the outline of a file (its top-level declarations, with struct and
enum members), completion, signature help, find references and rename,
semantic highlighting and inlay hints.

* Completion offers the names visible at the cursor (the procedure's locals
  declared before it, the file's and its imports' declarations, built-in
  names, keywords), the members after `x.` (also `a.b[i].`, through pointers;
  an enum's after `Enum.`, a module's after `Module.`) and directives after
  `#`. It works on what the last check knew, by name, so it also works in a
  line still being typed.
* Signature help shows the parameters of the procedure (each overload) whose
  call the cursor is in, and which argument it is at.
* References and rename cover every use the checker resolved, in every file
  of the checked programs: declarations, uses, struct members (`p.x`, `.{x =
  1}`), enum members and named arguments (`f(a = 1)`). Rename refuses names
  built into the compiler (and those of its embedded modules, such as
  `print`), names that are not identifiers, and a rename while a check is
  running (the positions would be the old text's). It cannot see names in
  code that is not checked: strings made into code (`#insert "..."`, `#code`
  that is never inserted), and templates of polymorphic procedures and macros
  that nothing instantiates.

```sh
ojay-lsp [--target x86_64|arm32|riscv32] [--main main.jai]... [-- <compiler options>]
```

* What is checked: the main programs given (`--main`), else each open file
  that no other checked program `#load`s or imports, as a program. Unsaved
  buffers are used instead of the files on disk. Each check is the
  compiler's front end (no code is generated, nothing is written, the
  workspaces a `#run` makes are not compiled) in a child process of its own,
  so neither a crash nor what a `#run` prints can disturb the server; a change
  while a check runs restarts it. Checks start 150 ms after the last change.
* `--target` picks the compiler whose target the code is checked for (its
  `CPU`, `OS` and pointer size, for `#if`), and the options after `--` are the
  compiler's (`-I <dir>`, `--os freertos`, `--target <triple>`, ...). Editors
  can pass the same as `initializationOptions`:
  `{"target": "arm32", "mainFiles": ["main.jai"], "args": ["-I", "modules"]}`
  (relative main files are relative to the workspace's root).
* Positions are UTF-16 code units, or UTF-8 when the client offers it
  (`positionEncoding`); published diagnostics carry the version of the text
  they are about.
* Every error is shown (see the errors paragraph under *Usage*); while there are syntax
  errors, only they are shown (the rest is still checked, for hover and
  definitions). Limits for now (see `TODO.md`): templates of polymorphic
  procedures and macros are known through their instances (code no call
  instantiates has none).
* `ojay-lsp --dump-analysis <file.jai> [<options>]` prints what one check
  gives (files, diagnostics, names and their definitions, the outline) as JSON,
  for debugging. `tests/lsp/test_lsp.py` is a client that tests the server.

* Semantic highlighting tells procedures, macros, structs, enums and their
  members, other types, modules, parameters, variables and constants
  (`readonly`) apart, marks declarations, and marks what is built into the
  compiler or its embedded modules (`defaultLibrary`).
* Inlay hints: the type a declaration infers (`x := 3` shows `: s64`; in a
  polymorphic procedure, each instance's: `: s64 | float32`), the parameter a
  literal argument is for (`scale(value: 1.5, factor: 2)`), and whether an
  `#if` is taken (`#if true: CPU == .X64`).
* Expansions: hovering over an `#insert` shows the code it inserted (also
  `add_build_string`'s build strings, where they are added), and over a
  macro's call the macro's body. The request `ojay/expansion` (`{textDocument,
  position}` -> `{title, text}` or null) gives the same to editors, for a
  command that shows it as a document.

`editors/vscode` is a VS Code extension (its README says how to build and
install it): the TextMate grammar for highlighting without the server,
`ojay-lsp` started for `.jai` files with settings for its target, main files
and compiler options, and the commands **Jai: Show Expansion** and **Jai:
Restart Language Server**. In Neovim, for example:

```lua
vim.lsp.config("ojay", { cmd = { "ojay-lsp", "--target", "arm32" }, filetypes = { "jai" },
                         root_markers = { ".git" } })
vim.lsp.enable("ojay")
```

## Language support

Implemented:

* Declarations: `x := 1;`, `x: int = 1;`, `x: int;` (zero/default init),
  `= ---` (uninitialized), constants `N :: 10;` (also struct and array
  literals of constants: `RED :: Color.{255, 0, 0};`, `T :: int.[1, 2];`), typed constants
  `N : s32 : 10;`, multiple declarations `a, b := 1, 2;` (`_` drops a
  value: `_, found := table_find(*t, key);`)
* Types: `s8..s64`, `u8..u64`, `int`, `float`/`float32`, `float64`, `bool`,
  `string`, `*T`, `[N]T`, `[]T`, `[..]T`, `Any`, `Type`, procedure types,
  `struct` (member defaults, anonymous `struct { }` / `union { }` members,
  `using` members, constants, `#place`, `#align`, `#this`), `union`, `enum` /
  `enum_flags` with explicit base types and values, type aliases, distinct
  types (`#type,distinct`) (see *Struct layout, constants and distinct types*
  below)
* Procedures: default and named arguments, multiple return values,
  variadic `..T` parameters (an array is passed to one as `f(..array)`, also
  to `print` / `sprint`: `print(format, ..args)`; parameters after the
  variadic one are passed by name, as in `join("a", "b", separator = ", ")`,
  and those without a default must be), procedure values, nested (non-capturing)
  procedures, short lambdas (see below), order-independent top-level declarations, `#foreign` /
  `#c_call` with `#system_library`, structs and unions by value across the
  C boundary, `#program_export` (see *C interop* below)
* Short lambdas: `(params) => expression` is a procedure whose body is
  `return expression;` (or just the expression when it has no value):
  `double :: (x: int) => x * 2;`, `apply((x) => x * x, 7)`. Parameters may
  leave out their types where the lambda is used as a procedure type (a
  typed variable, a parameter, `f: (int) -> int = (n) => n * 3;`), and take
  that type's parameter types, results and `#c_call`. Without `-> T` (which
  may be written: `(x: int) -> float => ...`) and without such a type, the
  results are the expression's type. For a polymorphic parameter like
  `f: (T) -> $R`, untyped parameters get the types the other arguments bind
  (`map(xs, (x) => x * 2)`), and the lambda's result binds `$R`. Like nested
  procedures, lambdas do not capture locals. With one parameter the
  parentheses may be left out: `apply(x => x * 2, 3)`, `twice :: x => x * 2;`.
  The body may be a block, `(x) => { y := x + 1; return y * y; }`, which takes
  its parameter types and results from the procedure type it is used as (an
  argument, a typed variable); without one it has no results.
  A lambda bound with `::` whose parameters have no types is a polymorphic
  procedure, each untyped parameter with a type variable of its own
  (`add :: (a, b) => a + b;` is `(a: $a_Type, b: $b_Type)`): `add(1, 2)`,
  `add(1.5, 2.0)`.
* Overloading: procedures with the same name in a scope form an overload set
  (also across imported modules; user procedures can overload built-ins such
  as `max`). The best fit wins: exact types, then constants that fit, then
  implicit conversions; an equally good overload declared nearer to the call
  wins over one from an import.
* Polymorphic procedures: `$T` in a parameter type introduces a type
  variable (later uses are plain `T`), inferred from the arguments through
  `$T`, `*$T`, `[]$T`, `[..]$T`, `[$N]$T`, procedure types (`f: (T) -> $R`)
  and polymorphic struct instances (`Vector($T, $N)`; a pattern with fewer
  arguments than the struct has parameters, `Table($K, $V)`, accepts any
  values for the others, and a bare `*Table` any instance; the return types
  can use the parameters' constants: `(t: *Table) -> t.Value_Type`). Untyped constants take
  their default type (`max_of(1, 2)` has `T = int`). Compile-time parameters
  are baked into the instance: `make :: ($T: Type) -> *T` is called as
  `make(int)`, and `$N: int` (or `$N := 10`) as `f(3, ...)`. In the body `T` is
  a type and a `Type` value (`size_of(T)`, `cast(T)`, `print("%", T)`). Each
  distinct set of bindings gets one instance. Polymorphic procedures take part
  in overloading (an equally good non-polymorphic overload wins) and work as
  operators and across modules; an instance is checked in the template's
  scope, and only when a call actually uses it.
* Polymorphic procedures as values: where a procedure type is expected (`f:
  (int) -> int = square;`, an argument `apply(square, 9)` or `map(xs,
  square)`, an assignment, a cast), the instance of that type is used.
  Procedures with compile-time parameters must be baked first. A
  polymorphic literal works the same way: `f: (int) -> int = (x: $T) -> T {
  return x * 3; };`, `h: (s8) -> s8 = (x: $T) => x - 1;`.
* A type variable introduced in the (first) return type, `convert :: (x:
  $T) -> $R`, takes the type the call's result is expected to have: `a:
  float = convert(7);`, an assignment, a typed parameter, a `return`, the
  other operand of an arithmetic operator. Without one it is an error.
* Type constraints: in `(e: *$T/Entity)` the type bound to `T` must be
  `Entity` or a struct with a `using` member that is (or `using`s) an
  `Entity`; `$T/Vec` with a polymorphic struct `Vec` accepts its instances;
  `$T/interface Has_Position` accepts any struct with all of
  `Has_Position`'s members (same names and types). A constraint that does
  not hold rules the procedure out of overloading.
* Auto-baking: a parameter `$$n: int` is baked into the instance (like
  `$n`) when the call passes a constant, and is an ordinary parameter
  otherwise, so `#if is_constant(n)` can choose code for each case. A
  default value is baked.
* Baking: `add_ten :: #bake_arguments add(b = 10);` is a copy of `add`
  without parameter `b`, which is the constant 10 in its body;
  `#bake_constants f(N = 3, T = float)` does the same for compile-time
  parameters (`$N`) and type variables (`$T`). Baking a `x: $T` parameter
  binds `T` to the value's type. If variables remain unbound the result is
  polymorphic (`show_any :: #bake_arguments show(label = "any");`). The
  values must be constants, the procedure must not be overloaded, and the
  result must be declared as a constant (`name :: #bake_...`).
* Polymorphic structs: `Vector :: struct ($T: Type, $N: int) { data: [N]T; }`
  (parameters can also be procedures: `Sorter :: struct ($T: Type, $less:
  (T, T) -> bool)`, used as `Sorter(int, ascending)` or with a literal; so
  can a procedure's compile-time parameters, `$f: (int) -> int`; `#if` of
  such a parameter is false when it is null),
  used as `Vector(float, 3)` in types and literals (`Vector(float, 3).{...}`),
  with default and named parameters (`Buffer(int, FILL = 7)`). Instances are
  cached by their parameter values, so `Vector(float32, 1 + 2)` is the same
  type, and are named like `Vector(float32, 3)` in diagnostics and `print`.
  The parameters of an instance are constants of its values too: `v.N`,
  `table.Key_Type`.
* Operator overloading: `operator + :: (a: V, b: V) -> V {...}` for binary
  operators, comparisons (`!=` falls back to `operator ==`), unary `-`,
  compound assignment (`operator +=`, else `a = a + b`), `#symmetric`, and
  indexing with `operator []`, `operator []=` and `operator *[]`
* `using`: struct members (`using pos: Vec2;`, also pointers: `using
  transform: *Transform;` makes `e.x` mean `e.transform.x`), parameters
  (`(using e: *Entity)`), local declarations (`using e := ...;`), and
  `using x;` / `using Enum_Type;` statements, also at top level (for the
  whole program or module, exported to `#import` and `M :: #import` when under
  `#scope_export`, or private to the module/file under `#scope_module` /
  `#scope_file`)
* `#as` struct members: with `#as using base: Entity;` a `Player` converts
  implicitly to an `Entity` (its `base`), and a `*Player` to a `*Entity`
  (`*p.base`), also through several levels; `#as value: float;` makes a
  struct usable as a `float`.
* Statements: `if`/`else` (with or without `then`), `ifx c then x = 1 else
  x = 2;` (an `ifx` whose branches assign, or one branch, is an `if`
  statement), `if x == { case ...; }`
  switches (on integers, enums, bools and strings) with `#through` and
  `#complete`, `while`, `for` over ranges, arrays and values with a
  `for_expansion` (`it`, `it_index`, named iterators, `for *`, `for <`,
  `remove it`), labeled
  `break`/`continue`, `defer`, `return`, compound assignment, parallel
  assignment
* Expressions: arithmetic, bitwise and shift operators, rotates `<<<` and
  `>>>` (and `<<<=` / `>>>=`: by the amount modulo the operand's width; the
  bits of signed integers rotate too), pointer arithmetic,
  `.*` / `<<` dereference, `cast(T)`, `cast,trunc(T)`, `xx`, `ifx`, struct
  literals `T.{...}` / `.{...}`, array literals `T.[...]` / `.[...]`, inferred
  enum members `.NAME`, `size_of`, `type_of`, `#char`, `#string`, `#file`,
  `#filepath` (the directory of the file, ending in `/`), `#line`, `#if`,
  `#compile_time` (true in code that runs at compile time, false in the
  program; not a constant, so `if #compile_time`, not `#if`), `#assert` (`#assert cond, "message";`), `#load`, `#location(x)` and `#caller_location`
  (see *Metaprogramming* below), `#procedure_of_call(f(x))` (the procedure a call would call; see *Metaprogramming*), `#procedure_name()` (the enclosing
  procedure's name; in a polymorphic instance the template's), `#exists(name)`
  / `#exists(Module.name)` (whether the name is visible there, a constant
  `bool` for `#if`), `is_constant(x)` (whether `x` is a compile-time constant;
  `x` is not evaluated; in an `#expand` macro also true for a parameter given
  a constant), `initializer_of(T)` (a procedure `(*T) -> ()` that sets a
  `T` to its default value, or null when that is all zeros)
* Literals: integers (`1_000`, `0xFF_FF`, `0b1010`), floats (`1.5`, `2.0e3`),
  and float bit patterns `0h3F80_0000`: 8 hex digits are a `float32`, 16 a
  `float64`, 4 a float16's bits (as a `float32`: `0h3c00` is 1.0)
* Procedure directives: `#deprecated` / `#deprecated "note"` (each call gets
  a compiler warning), `-> T #must` (dropping the result of a call is an
  error), `#no_abc` (no array bounds checks in the procedure's body),
  `#entry_point` (without a body, `start :: () #entry_point;` is a procedure
  that calls `main`; with one, only a flag), `#no_call` (only a flag:
  `Code_Procedure_Header.Flags.NO_CALL`), and
  `inline`: `f :: inline (x: int) {...}` inlines every call of `f`,
  `inline f(x)` that one call (also at `-O0`)
* Modules: `#import "Name"` finds `Name.jai` or `Name/module.jai` in a
  `modules` directory next to the importing file, in a `-I` directory, among
  the compiler's built-in/embedded modules, or in the shipped on-disk module
  directories (`$OJAY_MODULES_DIR` and `<prefix>/lib/ojay/modules`, searched
  automatically by all `ojay-*` compilers and `ojay-lsp`). Each
  module has its own scope: its declarations are visible where it is
  imported, imports are not transitive, and a program's own declarations take
  precedence. `M :: #import "Name";` makes them available only as `M.name`
  (procedures, types, constants), for built-in modules too. Each file starts
  in `#scope_export`; declarations after `#scope_module` are visible only in
  the module's own files (in the main program that changes nothing), and
  after `#scope_file` only in their own file, so two files (of a module or
  the program, `#load`ed or not) can each have a private declaration of the
  same name. The directive in effect also applies inside top-level `#if` and
  to what a top-level `#insert` declares. A `#load` inside a top-level `#if`
  (`#if CPU == .ARM32  #load "board.jai";`) declares the file's contents
  only when its branch is taken; each branch may load the same file.
* Module parameters: a module that starts with
  `#module_parameters (LOUD := false, COUNT: s64 = 1) (TRACE := false);` has
  them as constants (`COUNT : s64 : 1`, `LOUD :: false`), which an import sets:
  `G :: #import "Greeter"(LOUD = true, COUNT = 2);`. Each set of parameter
  values makes an instance of the module of its own: its own declarations,
  types (`G.Shape` is not `H.Shape`; a type mismatch between them names where
  each comes from), globals and top-level `#run`s. Imports whose parameters
  have the same values share one, however they are written: `(N = 2)`,
  `(N = 1 + 1)` and `(N = TWO)`, or no arguments and the defaults written out.
  The arguments are constants checked in the importing module. A block after
  the lists declares names of the module that the defaults may use:
  `#module_parameters (N := DEFAULT_N) { DEFAULT_N :: 3; }` (they are the
  module's declarations, visible in it and to importers). The second list
  holds program parameters: one setting for the whole program, which every
  instance sees, given in a second argument list
  (`#import "Greeter"()(TRACE = true)`) and only by the main program; setting
  them differently twice is an error. Unknown names, a parameter without a
  default that the import does not give, and arguments for a module without
  `#module_parameters` (or a built-in one) are errors.
* Compile-time execution: `#run` (see *Compile-time execution* below)
* Metaprogramming: `#code`, `#insert`, `#expand` macros and `#modify` (see
  *Metaprogramming* below)
* Runtime type information: `type_info(T)`, `Type_Info` and the
  `Type_Info_*` structs (see *Runtime type information* below)
* Runtime checks: array bounds checks; `assert(cond)`, `assert(cond,
  "message")`, `assert(cond, "x is %", x)` (formatted like `tprint`, only
  when the assertion fails), and `loc = ...` to report another location than the call
  (`check :: (x: int, loc := #caller_location) { assert(x > 0, loc = loc); }`)
* ojay extension: `#import "Console"` (all Jai, `src/modules/Console.jai`)
  reads the program's console input: `console_read(buffer, count)` (waits
  for input, then returns what there is: the count, 0 at the end of the
  input, -1 without console input) and `console_read_line()` (a line
  without its `\n`, allocated with `context.allocator`, and false at the
  end of the input). On Linux that is standard input; on the boards the
  debugger's console through semihosting (OpenOCD's standard input),
  otherwise the board's console (see "Bare-metal runtime behaviour").
  Reading waits; on bare metal no thread runs meanwhile.
* ojay extension for embedded targets: `#import "Hardware"` provides
  `volatile_load(p)` and `volatile_store(p, value)` for memory-mapped
  registers (integers, floats, enums, bools and pointers). Jai has no
  `volatile`, and without it the optimizer may merge or drop register
  accesses. `examples/blink.jai` uses them to blink the FRDM-MCXN947's LED.
  A pointer to a fixed address is a compile-time constant
  (`GPIO0 :: cast(*GPIO_Type) 0x4009_6000;`), so register blocks can be
  described as structs, as in CMSIS headers (see *Register definitions* below).
* The context and custom allocators (see *The context and allocators* below):
  `context`, `push_context`, `Context`, `Allocator`, `Allocator_Proc`,
  `Allocator_Mode`, `#add_context`, `#no_context`, temporary storage
  (`temporary_allocator`, `tprint`, `talloc`, `reset_temporary_storage`),
  `push_allocator`, and an allocator for each dynamic array
* Built-in modules: `Basic` (`print`, `sprint`/`tprint`, `write_string`,
  `alloc`, `free`, `realloc`, `New`, `NewArray`, `array_add`, `array_reserve`, `array_free`,
  `array_reset`, `assert`, `exit`, `memcpy`, `memset`,
  `to_c_string`, `get_command_line_arguments`, integer limits) and `Math` (`sqrt`, `sin`, `cos`, `tan`,
  `atan2`, `pow`, `floor`, `ceil`, `round`, `exp`, `log`, `PI`, `TAU`).
  These are built into the compiler. Both modules also have a part written
  in Jai (`src/modules/Basic.jai`, `src/modules/Math.jai`, compiled into the
  compiler like the Preload; only what a program uses is checked and
  compiled, so the others cost nothing):
  * Basic and Math: `min` and `max` (`(a: $T, b: T) -> T`), and in Math
    `abs` (`(x: $T) -> T`), polymorphic `inline` procedures for integers
    and floats (and distinct types of them; `#modify` rejects other types).
    In `min(3, x)` the constant takes `x`'s type (a typed argument for a
    plain `T` binds `T` when `$T` was given only an untyped constant);
    `min(1, 2.5)` is a `float32`. They are one declaration each
    (`src/scalar.jai`) that both modules offer, so importing both does not
    make the calls ambiguous, and a program's own overloads (`max` of two
    vectors) sit beside them.
  * Basic: polymorphic array procedures (`array_resize`, `array_copy`,
    `array_find`, `array_add_if_unique`, `array_insert_at`,
    `array_ordered_remove_by_index` / `_by_value`,
    `array_unordered_remove_by_index` / `_by_value`, `array_view`, `peek`,
    `peek_pointer`, `pop`), `swap`, strings (`to_string` of a C string or of
    data and count, `c_style_strlen`, `alloc_string`, `copy_string`,
    `compare`, `join` (`separator`, `before_first`, `after_last`),
    `is_digit`, `is_alpha`, `is_alnum`, `is_space`),
    `String_Builder` (a chain of buffers as in Jai: the first,
    `STRING_BUILDER_BUFFER_SIZE` bytes, inside the builder (4096; 512 on
    bare metal), the next ones from the builder's `allocator`, each
    `subsequent_buffer_size` bytes or as large as an append needs;
    `init_string_builder` (with a buffer size), `append` of a string, bytes
    or a byte, `print_to_builder`, `builder_string_length`,
    `builder_to_string`, `write_builder`, `reset` (keeps the buffers for
    reuse), `free_buffers`, `expand`, `ensure_contiguous_space`,
    `get_base_buffer`, `get_current_buffer`, `get_buffer_data`; a builder
    must not be copied once used), enums (`enum_names`, `enum_values_as_s64`
    (both T's own tables), `enum_values_as_enum` (a new array),
    `enum_range`, `enum_lowest_value`, `enum_highest_value`,
    `enum_range_given_info`), and `log` / `log_error`, which format like
    `sprint` and call `context.logger` with a `Log_Info` (`location`, the
    caller's unless `loc` is given, `common_flags` from `flags`, and
    `user_flags`, and `section`: the `section` argument, else
    `context.log_section`, a `*Log_Section` with a `name`; `log_error` sets
    `Log_Flags.ERROR`, which the default logger writes to stderr).
  * Math: `clamp` (polymorphic), `lerp`, `PI64`, `TAU64`, `Vector2`,
    `Vector3`, `Vector4` (`x`, `y`, ... and `component[i]`), `make_vector2/3/4`,
    the operators `+ - * /` (per component, and `*` / `/` by a scalar),
    unary `-` and `==`, `dot`, `cross`, `length`, `length_squared`,
    `distance`, `normalize` (leaves vectors shorter than `epsilon`
    unchanged) and `lerp` of vectors; `Matrix2`, `Matrix3` and `Matrix4`
    (row-major `_11` .. `_44`, also `coef[row][column]`, `floats`, and a
    Matrix4's rows as `v[i]`), `Matrix2_Identity` / `Matrix3_Identity` /
    `Matrix4_Identity`, `*` (with
    matrices, vectors and scalars), `+`, `-`, `==`, `multiply`,
    `transform_point`, `transform_vector`, `transpose`, `determinant`,
    `inverse` (and whether there is one), `make_translation_matrix4`,
    `make_scale_matrix2/3/4`, `make_rotation_matrix2` (an angle in radians),
    `make_matrix3` / `make_matrix4`,
    `make_look_at_matrix`, `make_projection_matrix` (OpenGL clip space) and
    `make_orthographic_projection_matrix`; `Quaternion` (`x`, `y`, `z`, `w`),
    `Quaternion_Identity`, `make_quaternion`, `set_from_axis_and_angle`,
    `make_quaternion_from_axis_and_angle`, `get_axis_and_angle`, `*` (the
    Hamilton product), `+`, `-`, `dot`, `length`, `conjugate`, `inverse`,
    `normalize`, `rotate`, `nlerp`, `slerp`, `get_rotation_matrix` and
    `rotation_matrix`.
  * Hash_Table (all Jai, `src/modules/Hash_Table.jai`, `#import
    "Hash_Table"`): `Table(Key_Type, Value_Type)` with open addressing,
    `init`, `deinit`, `table_add`, `table_set`, `table_find` (value and
    whether found), `table_find_pointer`, `table_contains`, `table_remove`,
    `find_or_add`, `table_reset`, `table_ensure_space`, `get_hash`
    overloads and `fnv1a_hash`; `for table` gives the values as `it` (`for
    *` pointers to them) and the keys as `it_index`, and `remove it` works.
    Keys can be integers, enums, bools, floats, pointers and strings, or
    anything when the table is given procedures to hash and compare them:
    `Table(Point, string, hash_point, points_equal)` (parameters
    `given_hash_function` and `given_compare_function`). A table allocates
    from `context.allocator` (or the `allocator` set before the first add).
  * String (all Jai, `src/modules/String.jai`): `equal`, `equal_nocase`,
    `compare_nocase`, `starts_with` / `begins_with`, `ends_with`,
    `find_index_from_left` / `_from_right` (of a string or a byte),
    `find_index_of_any_from_left` / `_from_right`, `contains`, `is_any`,
    `count`, `slice`, `advance`, `trim` / `trim_left` / `trim_right`,
    `split_from_left` / `split_from_right`, `split` (allocates the array;
    the pieces are views), `replace`, `to_upper` / `to_lower` (of a byte),
    `to_upper_copy`, `to_lower_copy`, `to_upper_in_place`,
    `to_lower_in_place`, `string_to_int` (with a base) and `string_to_float`
    (value, success, remainder), and paths (`path_filename`,
    `path_strip_filename`, `path_extension`, `path_strip_extension`).
  * Random (all Jai, `src/modules/Random.jai`): xorshift128+ with its state
    in the context (`#add_context random_state`): `random_seed`,
    `random_get` (64 bits), `random_get_zero_to_one`, `_open`, `_float64`,
    and `random_get_within_range` (floats, or integers inclusive).
  * File (all Jai, `src/modules/File.jai`): `File`, `file_open`
    (`for_writing`, `keep_existing_content`, `log_errors`), `file_close`,
    `file_write`, `file_read`, `file_length`, `file_seek`
    (`File_Seek_Type`), `file_tell`, `read_entire_file` (`zero_terminated`),
    `write_entire_file`, `file_exists`, `file_delete`, `file_move`,
    `make_directory_if_it_does_not_exist`. On Linux it calls the C library.
    On bare metal the files are the debugger's, through semihosting file
    calls (`SYS_OPEN`, `SYS_READ`, `SYS_WRITE`, `SYS_SEEK`, `SYS_FLEN`,
    `SYS_REMOVE`, `SYS_RENAME`) relative to the directory the debugger runs
    in (`tools/run_mcxn947.py --dir`; by default both board runners use a
    temporary directory). Each call stops the core while the debugger does
    it. Without a debugger that handles semihosting every call fails
    (`file_open` returns false), and semihosting cannot make directories
    (`make_directory_if_it_does_not_exist` is false). The module tracks file
    positions for `file_tell` itself (at most 16 files open at once).
  * Thread (all Jai, `src/modules/Thread.jai`): `Thread` (`proc`, `data`,
    `index`, `result`, `stack_size`), `thread_init` (also `stack_size`),
    `thread_start`, `thread_is_done` (waiting up to some milliseconds, -1:
    until done), `thread_deinit`, `thread_yield`, `thread_set_time_slice`
    (bare metal); `Mutex` (`init`, `lock`, `unlock`, `destroy`), `Semaphore`
    (`init`, `signal`, `wait_for` with a timeout, `destroy`); `atomic_add` (integers), `atomic_swap` and
    `compare_and_swap` (integers and pointers), polymorphic over values of
    1, 2, 4 and 8 bytes: integers, enums and distinct types of them
    (`#modify` rejects other types). The runtime does them with the target's
    atomic instructions (x86 `lock`, Arm LDREX/STREX, RISC-V LR/SC and AMOs). A program that imports it has a current context per thread:
    each thread runs in a copy of the context `thread_init` was called in,
    with its own temporary storage and `context.thread_index` (the main
    thread's is 0).
    * Linux: POSIX threads; the current context is a thread-local variable.
    * Bare metal: threads on the one core, cooperative unless the program
      turns on time slicing. A thread runs until it yields: `thread_yield`,
      or a wait in `thread_is_done`, `lock` or `wait_for` (which yield until
      the thing happens). The threads take turns in the order they were
      started, after the main thread. With `thread_set_time_slice(ms)` (an
      ojay addition; on Linux it does nothing) a thread that runs `ms`
      milliseconds without yielding is switched out for the next one, at any
      instruction (`thread_set_time_slice(0)` turns it off again); the
      heap, `print` / `write_string` and the module's own data are guarded
      against that, and the program's shared data needs atomics, a `Mutex`
      or a `Semaphore`, as with threads on an operating system. Each thread
      has its own stack (`stack_size` bytes, default 4096, allocated by
      `thread_start` with the allocator `thread_init` was called with). Its
      lowest 256 bytes are a guard: on the Cortex-M33 the stack limit
      register stops the thread before it reaches them (a fault, exit status
      134), and a thread that wrote into them anyway (RISC-V) stops the
      program at its next yield or when it ends. Every switch is an
      exception (PendSV on Cortex-M; `ecall` or the timer's interrupt on
      RISC-V), which saves all of the thread's registers (FPU ones too) and
      the current context pointer on its stack, so a `push_context` stays in
      effect across switches; a thread's stack also holds the frames of the
      interrupts taken while it runs. The waits' timeouts are milliseconds of
      the runtime's clock: SysTick at 1 kHz on Cortex-M (counting the core
      clock, which the board script gives as `__ojay_core_clock_hz`: 48 MHz
      on the MCX N947, 20 MHz on the MPS2 AN505; 48 MHz when a script does
      not say), SYSTIMER on the ESP32-C6 and the CLINT's `mtime` on the
      generic RISC-V runtimes (QEMU `virt`); the slices are SysTick's, the
      ESP32-C6's SYSTIMER alarm 0 (CPU interrupt 9) and `mtimecmp`. A wait
      without a timeout whose thread cannot be woken (every other thread
      waits without a timeout too, and a whole round changed nothing) is a
      deadlock, which stops the program. 64-bit atomics mask interrupts
      (these cores have no 64-bit exclusive access; the narrower ones are
      lock-free); `signal` may be called from an interrupt handler.
    * Under an RTOS (`OS == .FREERTOS` or `.ZEPHYR`): RTOS tasks, mutexes and
      semaphores, preemptive (see *Running under an RTOS*).
  * Compiler (all Jai, `src/modules/Compiler.jai`; compile time only):
    `Code_Node` and its node types, `compiler_get_nodes`, `compiler_get_code`,
    `get_children`, and the message loop (`get_current_workspace`,
    `compiler_begin_intercept`, `compiler_wait_for_message`,
    `compiler_end_intercept`, `add_build_string`, `Message`,
    `Message_Import`, `Message_File`, `Message_Typechecked`,
    `Message_Phase`, `Message_Complete`) and workspaces
    (`compiler_create_workspace`, `add_build_file`, `Build_Options`,
    `get_build_options`, `set_build_options`, and intercepting another
    workspace's messages); see "Metaprogramming".
    Program_Print (`src/modules/Program_Print.jai`): `print_expression`,
    `expression_to_string`, `operator_to_string`.
  * POSIX (all Jai, `src/modules/POSIX.jai`; Linux on x86-64 and AArch64,
    which it `#assert`s; where their glibc differs, `struct stat`,
    `nlink_t`, `blksize_t`, `O_DIRECTORY` and `O_NOFOLLOW`, each target
    has its own): the common C library and POSIX calls as `#foreign`
    declarations: files (`open`, `openat`, `creat`, `read`, `write`,
    `pread`, `pwrite`, `readv`, `writev`, `lseek`, `close`, `fsync`,
    `ftruncate`, `dup`, `dup2`, `pipe`, `fcntl`, `isatty`, `stat`, `fstat`,
    `lstat`, `access`, `chmod`, `umask`, `unlink`, `rename`, `link`,
    `symlink`, `readlink`, `mkdir`, `rmdir`, `chdir`, `getcwd`, `opendir` /
    `readdir` / `closedir`, `poll`), processes (`getpid`, `getppid`,
    `getuid`, ..., `fork`, `execv`, `execvp`, `waitpid`, `_exit`, `kill`,
    `raise`, `signal`, `getenv`, `setenv`, `unsetenv`, `sysconf`, `uname`,
    `gethostname`, `sched_yield`), time (`time`, `clock_gettime`,
    `clock_getres`, `gettimeofday`, `nanosleep`, `sleep`, `usleep`,
    `localtime_r`, `gmtime_r`, `mktime`, `timegm`, `strftime`), dynamic loading
    (`dlopen`, `dlsym`, `dlclose`, `dlerror`, `RTLD_*`) and errors
    (`errno()`, `set_errno`, `strerror`). The types have glibc's x86-64
    layouts (`stat_t` is `struct stat`; `timespec`, `timeval`, `tm`,
    `utsname`, `dirent`, `pollfd`, `iovec`, `DIR`), with the C type names
    (`off_t`, `pid_t`, `mode_t`, ...) and constants (`O_*`, `SEEK_*`,
    `S_IF*`, `E*`, `SIG*`, `CLOCK_*`, `POLL*`, `DT_*`, `_SC_*`, ...); the
    macros are procedures (`S_ISDIR(mode)`, `WEXITSTATUS(status)`, ...).
    `tools/check_c_abi.py` checks all of it against the C headers. The
    static x86-64 runtime has no C library, so programs that use the module
    link with the hosted one.
  * Linux graphics, multimedia and dynamic-loading modules (on-disk in
    `modules/`, staged to `<prefix>/lib/ojay/modules/` and found automatically
    by `ojay-x86_64` and `ojay-lsp`; every module `#assert`s
    `OS == .LINUX && (CPU == .X64 || CPU == .ARM64)` so bare-metal `arm32` and
    `riscv` targets stay lean and reject them cleanly):
    * `Dynamic_Library`: ergonomic wrapper over POSIX `dlopen`/`dlsym`/`dlclose`/`dlerror`
      (`Library_Handle`, `open_library`, `try_open_library`, `close_library`,
      `get_symbol`, `get_proc`, `last_library_error`).
    * `SDL3`: SDL 3 bindings (`SDL3/SDL.h` + `SDL3/SDL_vulkan.h`: windowing,
      events, input, audio, 2D renderer, OpenGL/Vulkan/GPU hooks) plus version,
      keycode, rect and `SDL_GetErrorString()` helpers (`#system_library "libSDL3"`).
    * `GL`: OpenGL 4.6 Core Profile constants, types, and `gl: GL_Procedures`
      (exported via `using gl;`), populated at runtime by `gl_load(SDL_GL_GetProcAddress)`,
      `gl_load(eglGetProcAddress)` or `gl_load_from_library()`.
    * `GLES3`: OpenGL ES 3.2 constants, types, and `gles3: GLES3_Procedures`
      (`gles3_load`, `gles3_load_from_library`).
    * `EGL`: EGL 1.5 bindings + Wayland/X11/GBM/surfaceless platform constants
      (`#system_library "libEGL"`).
    * `Vulkan`: Vulkan 1.4 Core + Linux WSI (Wayland, Xlib, XCB) bindings with
      `#module_parameters (LINK_VULKAN := true)`:
      `#import "Vulkan"` links `#foreign libvulkan`, while
      `#import "Vulkan"(LINK_VULKAN = false)` has zero link-time dependency on
      `libvulkan` and loads commands dynamically via `vk_load_library()`,
      `vk_load_global(SDL_Vulkan_GetVkGetInstanceProcAddr())`,
      `vk_load_instance(instance)` and `vk_load_device(device)`.
    * `Wayland`: `wayland-client` core bindings and inline protocol helpers
      (`#system_library "libwayland-client"`).
    * `X11`: Xlib / Xutil / keysym bindings and `DefaultScreen`/`RootWindow`
      helpers (`#system_library "libX11"`).
    * `FreeType`: FreeType 2 font-rasterization bindings (`#system_library "libfreetype"`).
    * Binding generator: `tools/c2jai.py` (libclang-based C header to Jai
      binding generator with exact struct layout verification via
      `#assert size_of(...) == N`, anonymous structs/unions, bitfield packing,
      macro constant evaluation, `#foreign` / `#elsewhere`, and `--proc-struct`
      dynamic loader tables) and `tools/gen_modules.py` to regenerate the
      shipped bindings from installed system headers. `tools/check_c_abi.py`
      verifies the generated bindings against installed C headers with clang.
  Differences from Jai's modules: `array_reserve` and `String_Builder`
  memory come from the array's / builder's allocator (`context.allocator`
  when it first grows), and a `Log_Section` only has a `name`.
  `print` shows anonymous struct and union members inline, so a `Vector3`
  prints as `{1, 2, 3}`.
  The allocating ones use `context.allocator`; `alloc`, `free`, `realloc`,
  `New` and `NewArray` also take an explicit allocator (`alloc(n, a)`,
  `New(T, allocator = a)`), and `New` / `NewArray` take `initialized = false`.
  `get_command_line_arguments()` returns the program's arguments as a
  `[] string`, the program name first; the array and strings belong to the
  runtime (do not free them). Bare-metal programs get theirs from the
  debugger or simulator through semihosting (`SYS_GET_CMDLINE`: the line is
  split at spaces, `"double quotes"` group words; `tools/run_mcxn947.py
  --arg=x`, `tools/run_esp32c6.py --arg=x`, QEMU's `-semihosting-config
  ...,arg=x`), and an empty array without semihosting; `#run` code gets an
  empty array. Jai's `__command_line_arguments: [] *u8` (in the Preload,
  visible without imports) has the same arguments as C strings; the `main`
  the compiler makes fills it in from `argc` / `argv`, so it is empty under
  `#run` and in an object without `main`.

What is not implemented yet is listed in [`TODO.md`](TODO.md).

### Struct layout, constants and distinct types

```jai
S :: struct {
    N :: 3;                  // a constant: S.N, also s.N
    data: [N] int;
    T :: float32;            // a type constant: x: S.T;
    make :: () -> S { ... }  // a procedure constant: S.make()
    next: *#this;            // #this: the struct (in a polymorphic struct, the instance)
}
Overlay :: struct { a: s64; #place a; b: float64; }   // b overlaps a
Aligned :: struct { tag: u8; v: [4] float32 #align 16; }   // v at offset 16
Handle  :: #type,distinct u32;                          // a type of its own
```

* Constants: `name :: value;` (and `name : T : value;`) in a struct body.
  They take no space. Inside the body (member types, defaults, the
  procedures declared there) they are visible by name, outside as `S.N`,
  `value.N` or `pointer.N` (a member of the same name wins; the value before
  the `.` is not evaluated). A constant can be a number, string, bool, type,
  procedure (overloads, polymorphic procedures and `#expand` macros
  included), struct or enum. In a polymorphic struct each instance has its own
  (`Buf :: struct ($N: int) { SIZE :: N * 2; }`, `Buf(4).SIZE`). Constants
  made by an `#insert` in the body work the same way. They are resolved once
  the struct is laid out, so `N :: size_of(S);` works; a member type that
  needs such a constant is circular. Assigning to one is an error.
* `#place m;` before members makes the next member start at earlier member
  `m`'s offset (aligned up to its own alignment); the ones after it follow on
  from there, as Jai's pre-union idiom. The struct's size and alignment
  cover every member. Rules for initialization: two members that overlap may
  not both have a default value (their own or their type's); a struct literal
  may not set two members that overlap; and a member set in a literal
  replaces the defaults of the members it overlaps (they are not written at
  all, so the bytes outside the set member are zero). `print` shows every
  member, each read from its own offset. `#place` is not allowed in a union.
  A member of type `void` takes no space: it marks an offset for `#place`
  (`start: void; lo, hi: u16; #place start; whole: u32;`). It cannot have a
  value or be set in a literal (positional values skip it), `*s.start` is its
  address (a `*void`), `print` leaves it out, and Type_Info lists it with
  type `void`. Unions cannot have void members.
* `x: T #align N;` (after the type, or after `= value`): the member's offset
  is a multiple of N, a power-of-two constant, and the struct's alignment is
  at least N; it sets `Type_Info_Struct.Textual_Flags.ALIGNED`. Locals, globals,
  temporaries and struct members of such a type get that alignment. `New` and
  `NewArray` of a type aligned more than the heap guarantees (8 bytes on
  32-bit targets, 16 on x86-64) ask the runtime's heap for an aligned block,
  which `free` takes as usual; so do dynamic arrays of such a type
  (`array_add`, `array_reserve`), which move to a new aligned block when they
  grow instead of resizing in place. Other allocators are asked with the
  mode `ALLOCATE_ALIGNED` (an ojay extension: `size` bytes aligned to
  `old_size`), which `temporary_allocator` handles too; one that returns null
  for it (as Jai allocators do for modes they do not know) is asked with
  `ALLOCATE`, and a block that is then not aligned stops the program with a
  message.
* `S :: struct #no_padding { a: u8; b: u32; }`: the members follow each other
  without gaps and the struct's alignment is 1 (here `size_of(S)` is 5), as
  in a C packed struct; a member's own `#align` still counts. It sets
  `Textual_Flags.NO_PADDING`. Loads, stores and copies of its members through
  the struct are marked unaligned (LLVM splits them on targets that need
  aligned accesses), and such a member passed as an `Any` (`print("%", s.b)`)
  is copied first; a pointer taken to a member (`*s.b`) is an ordinary
  pointer and may be misaligned, as in C. A `#no_padding` struct is not passed by value to C.
* `#align N` also works on variables, local or global
  (`buffer: [64] u8 #align 32;`, `x := 0 #align 16;`), also in `#run` code;
  not on constants or parameters.
  `#align` on a struct (`} #align 64`) is rejected: in Jai it has no effect
  there.
* `#this` in a struct body is the struct (`next: *#this;`, the instance in a
  polymorphic struct); in a procedure body it is the procedure itself
  (`return n * #this(n - 1);`). Elsewhere, and in `#expand` macro bodies, it is
  an error.
* The layout is computed once (the type table), and codegen, the `#run`
  interpreter, `size_of`, `Type_Info` and the C ABI all use it, so it is the
  same on every target and at compile time. In LLVM, a struct with `#align`
  padding has explicit padding elements, and members that overlap an earlier
  one are reached by byte offset.
* `Name :: #type,distinct T;` makes a type with T's layout (and kind) that is
  not T: there is no implicit conversion between them, in either direction,
  nor to other types (also not `Handle` to `u64`). `cast` and `xx` convert
  either way (also between a distinct struct or array and its base). The
  operators of T work on two values of the distinct type, and an untyped
  constant converts to it (`h: Handle = 5;`, `h + 1` is a Handle), as for T
  itself; mixing it with a T (`h + u`) is a type mismatch. Overload
  resolution, polymorphic inference (`$T` binds to Handle) and `operator`
  overloads see it as a type of its own. It works for numbers, floats,
  strings, pointers, arrays, enums (their values) and structs (members,
  defaults, literals `Point.{1, 2}`, `S.N` constants), and across
  the C ABI it is its base type. `Alias :: Handle;` is an alias of it, not
  another distinct type. A distinct type must be declared as a named
  constant. `type_info(Handle)` is a `*Type_Info_Variant` (see *Runtime type
  information*), and diagnostics, `type_of` and `print` use its name.
* `Name :: #type,isa T;` is a distinct type that also converts implicitly to
  T (and from there as T does: an isa `u8` becomes an `s64` argument), but
  not back, nor to other distinct types. In overloading, converting to its
  own base is preferred to every other conversion, so `f(u32)` beats
  `f(s64)` for an isa `u32`, and an isa of an isa picks the nearer base.
  Mixed with its base in an operator (`i + u`), the result has the base
  type. Its Type_Info_Variant has `variant_flags` `.ISA`.
* Differences from Jai: struct constants' `offset_in_bytes` is 0; an untyped
  constant converts to a distinct numeric type implicitly; `#type,isa`
  follows the description above (Jai's exact rules for distinct and isa types
  are not documented publicly); Type_Info_Variant has only `name`,
  `variant_of` and `variant_flags`.

### Inline assembly

```jai
SHIFT :: 2;
#if CPU == .ARM32 {
    enable_interrupts :: () { #asm { cpsie i } }
    add_and_shift :: (x: s32, y: s32) -> s32 {
        #asm {
            add x, x, y      // x and y are the variables: registers chosen by the compiler
            lsl x, x, #SHIFT // a named integer constant becomes its value
        }
        return x;
    }
}
```

* `#asm { ... }` in a procedure body holds the target's own instructions
  (Intel syntax on x86-64, as in Jai; ARM unified syntax on Cortex-M; the
  RISC-V syntax on the ESP32-C6), separated by `;` or newlines, with `//`
  and `/* */` comments. Text before the `{` (Jai's CPU feature list) is
  ignored.
* An identifier that names a variable (a local, parameter or global of an
  integer, enum, float or pointer type) is an operand: the compiler puts it
  in a register (a general one; on x86-64 an SSE register for floats, on ARM
  a VFP one), reads it before the block and writes it back after. A named
  integer constant becomes its value. Other names (registers such as `rsp`,
  special registers such as `PRIMASK`, CSRs such as `mstatus`, mnemonic
  suffixes such as `.f32`) stay as written, so a variable named like a
  register hides it. Labels defined in the block (`again:`) are made unique to
  each copy of it (inlining, macros); use them rather than numeric labels.
  A line in quotes (`"wfi"`) is passed on unchanged.
* Registers, as in Jai: `name: gpr;` declares a general register and
  `name: vec;` a float / vector one (SSE on x86-64, VFP on ARM), chosen by
  the compiler, for the block's own use (no value before or after it).
  `name: gpr === reg;` declares it in a given register, and `x === reg;`
  puts a variable operand in one, for instructions with fixed registers
  (x86 `div`, `cpuid`, shifts by `cl`; calls on ARM / RISC-V). On x86-64
  `reg` may be Jai's short `a`, `b`, `c`, `d` or any width's name (`rax`,
  `eax`, `r8`, `xmm1`); on ARM `r0` .. `r12`, `lr`, `s0` .. `s31`; on RISC-V
  the ABI names (`a0`, `t1`, ...) or `x5` .. `x31`. The stack and frame
  pointers cannot be pinned.
* A register can also be declared where it is first used, as in Jai:
  `mov t:, x` declares `t` a general register, and `movss v: vec, x`,
  `udiv q: gpr === r3, a, b` give the kind and a fixed register. Later
  instructions of the block use it by name. (A name followed by a colon
  counts as a declaration only before a `,`, the end of the instruction,
  `gpr` / `vec` or `===`, so `fs:[...]`, `fs:0x28` and `#:lower16:` stay as
  written.)
* `#bytes 0x0f, 0x0b` puts the bytes themselves into the code (an assembler
  `.byte` directive), for instructions the assembler does not know; the
  bytes are integers or named integer constants.
* Every block is volatile and clobbers memory (and the flags), so the
  compiler neither removes nor moves it, and memory is reread after it. The
  registers named in the block (other than its operands; not the stack or
  frame pointer) are clobbered: the compiler keeps nothing there across the
  block (an ojay rule: Jai's assembler knows each instruction's registers,
  ojay passes the text on). An instruction that changes a register it does
  not name (x86 `cpuid`, `div`) needs that register declared, pinned
  (`b: gpr === b;`), which also makes it clobbered. Assembler errors are
  reported at the block. `#asm` cannot run in `#run` code.
* `CPU` (`CPU_Tag`: `.X64`, `.ARM32`, `.RISCV32`, `.ARM64`) and `OS`
  (`Operating_System_Tag`: `.LINUX`, `.NONE` on bare metal, `.FREERTOS` and
  `.ZEPHYR` under those RTOSes (`--os`), ...) are constants for the target,
  for `#if`.

### C interop

```jai
libc :: #system_library "libc";
div_t :: struct { quot, rem: s32; }
div :: (numer: s32, denom: s32) -> div_t #foreign libc;   // a C function

Vec3 :: struct { x, y, z: float32; }
scale :: (v: Vec3, k: float32) -> Vec3 #c_call { return .{v.x * k, v.y * k, v.z * k}; }
apply :: (f: (Vec3, float32) -> Vec3 #c_call, v: Vec3) -> Vec3 #foreign;  // C calls f back
on_event :: (e: Event) -> s32 #c_call #program_export "app_on_event" { ... }  // C calls it by name
```

* `f :: (x: int) -> int #elsewhere [library] ["symbol"];` declares a procedure
  defined in another object compiled by ojay, with ojay's calling convention
  (any parameter and result types, several results, default arguments,
  procedure values). That object exports it with `#program_export` (optionally
  `#program_export "symbol"`) without `#c_call`: an external symbol with
  ojay's convention rather than C's. The symbol is the procedure's name unless
  given; both sides must declare the same signature (and the same types).
  `#elsewhere` procedures cannot be `#c_call` (C functions are `#foreign`),
  polymorphic or macros, and cannot be called at compile time. Each object
  has its own context, temporary storage and globals.
* `name: T #elsewhere [library] ["symbol"];` declares a global variable
  defined outside the program (by C code or a library, as `extern T name;` in
  C): `environment: **u8 #elsewhere libc "environ";`. The symbol is the
  variable's name unless given. It has no value of its own and does not exist
  at compile time (`#run` code that uses it is an error).
* `#foreign` procedures are C functions; `#c_call` procedures are Jai
  procedures with the C calling convention, which C can call through a
  function pointer (a procedure value) or, with `#program_export` (optionally
  `#program_export "symbol"`), by name. Calling a `#c_call` procedure from Jai,
  directly or through a value of a `#c_call` procedure type, uses the C
  convention too.
* Parameters and results can be integers, floats, `bool`, enums, pointers,
  procedure values, structs (nested, with fixed arrays) and unions. A Jai
  struct has the C layout of the same members in order: write the C side as
  `typedef struct { int8_t a; double d; } ID;` for `ID :: struct { a: s8;
  d: float64; }`; `bool` is C's `bool`, an `enum u8` is a `uint8_t`, `[3]u8` is
  `uint8_t name[3]`. Inside a struct, a `string` or `[]T` member is
  `struct { int64_t count; T *data; }` and an `Any` is two pointers.
* Not C types, so rejected as a parameter or result: `string`, array views,
  dynamic arrays, `Any`, `Type` and fixed arrays (C passes arrays as
  pointers; put the array in a struct). Also rejected: more than one return
  value.
* A string constant (a literal, or a constant declared with one) converts
  to `*u8`: it is zero-terminated, so `open("/tmp/x", O_RDONLY)` works. A
  string variable does not (pass `s.data` of a constant, or `to_c_string(s)`).
* C varargs: a `#foreign` procedure or `#c_call` procedure type whose last
  parameter is `args: ..` (or `..Any`), like
  `printf :: (format: *u8, args: ..) -> s32 #foreign libc;`,
  takes any number of further arguments, passed as C passes them: integers
  narrower than 32 bits and bools as `int`, `float32` as `double`, an
  integer constant as `int` if it fits (as in C), else `s64`; pointers and
  wider integers as they are. Strings, structs and arrays cannot be passed
  (pass `s.data` or `to_c_string(s)`). On Arm the whole call uses the base
  (soft-float) convention, as C does for variadic functions. `#c_call`
  procedure definitions written in Jai cannot be variadic.
* Structs with `#align` members are C structs with `_Alignas` members, and
  overlapping `#place` members are an anonymous union in C
  (`a: s64; #place a; lo, hi: u32;` is
  `struct { union { int64_t a; struct { uint32_t lo, hi; }; }; }`); both pass
  by value as clang and GCC pass those (`tests/run/c_abi_layout.c` checks the
  layout with `_Static_assert`). `void` members take no space. Distinct types
  are passed as their base type.
* Empty structs (`struct {}`) are what GNU C makes of `struct {}`: size 0,
  and as a parameter or result they take no register or stack slot (as with
  clang and GCC; C++ would give them size 1).
* The lowering follows each target's C ABI exactly as clang does, so C code
  compiled with clang or GCC links with it:
  * x86-64 Linux, System V AMD64 psABI 3.2.3: each eightbyte of a struct of
    up to 16 bytes is classified INTEGER or SSE and passed in general or
    `xmm` registers (`{float, float, float}` becomes `<2 x float>, float`);
    larger structs, and structs that no longer fit in the remaining
    registers (6 integer, 8 SSE), are copied to the stack (`byval`); results
    over 16 bytes are written to memory the caller passes (`sret`).
  * Arm Cortex-M33 with hard float, AAPCS32 §5.3.5, §6.4-6.5 (VFP variant):
    homogeneous aggregates of 1 to 4 `float32`s or 1 to 4 `float64`s go in
    VFP registers (s0-s15 / d0-d7) and come back in them; other structs are
    passed as 4-byte (or 8-byte, if 8-aligned) words in r0-r3 and then on the
    stack, split between them if needed (over 64 bytes `byval`). Results of
    up to 4 bytes come back in r0, larger ones through `sret`.
  * RISC-V ilp32 (ESP32-C6, soft float), RISC-V psABI integer calling
    convention: structs of up to 8 bytes in one or two registers (or a
    register and the stack); larger ones by reference to a copy the caller
    makes; results up to 8 bytes in a0/a1, larger ones through `sret`.
  * RISC-V ilp32f / ilp32d (`--features +m,+a,+c,+f[,+d] --abi ilp32f|ilp32d`,
    for chips with an FPU): additionally floats (up to 32 / 64 bits) in
    fa0-fa7, and structs of one float, two floats, or a float and an
    integer (nested structs and arrays flattened) in FP and integer
    registers while enough are free, as the psABI's hardware floating-point
    convention says. Such programs link with the generic RISC-V runtimes
    `libojayrt_riscv32_ilp32f.a` / `libojayrt_riscv32_ilp32d.a` (see
    *Linking*); the ESP32-C6's runtime is ilp32.
  * AArch64 Linux (`--target aarch64-unknown-linux-gnu` with any ojay
    compiler; AAPCS64): homogeneous aggregates of 1-4 floats or doubles in
    v0-v7, other structs of up to 16 bytes in one or two x registers (as
    pointers when they are only pointers), larger ones by reference to a
    copy the caller makes and results through x8 (`sret`). Programs link
    with the hosted runtime `libojayrt_aarch64_hosted.a` (see *Linking*).
  * Integers narrower than 32 bits and `bool` are sign- or zero-extended as
    C expects (`signext` / `zeroext`; on AArch64 the callee extends them).
* `#c_call` procedures have no context and no hidden parameter, so the C
  prototype is exactly the Jai signature.
* The classification is in `src/abi.cpp`. `tools/check_c_abi.py` compiles
  the same prototypes with clang and with each ojay compiler and compares
  the signatures (about 100 per target). It also compiles the runtime with
  clang for each runtime library (the CMake flags, ilp32f / ilp32d
  included) and checks that every `__ojay_*` entry point a program
  compiled with the matching ojay compiler and ABI declares has the
  runtime's signature. Finally it checks module POSIX against the C
  headers of each of its targets (the host's for x86-64, the
  aarch64-linux-gnu cross glibc's for AArch64): each struct's size and
  member offsets and sizes, each constant's value (from clang's IR of a C
  file, and from a Jai program that prints the module's at compile time
  from its type information) and each function's signature. `tests/run/c_abi.jai` with
  `c_abi.c` runs both directions against GCC-compiled C.
* On other targets (a `--target` triple not listed above) only scalars may
  cross the C boundary.

### Compile-time execution

`#run` executes code while compiling:

```jai
make_crc_table :: () -> [256]u32 { ... }
CRC_TABLE :: #run make_crc_table();     // a constant [256]u32
buffer: [#run compute_size()]u8;        // anywhere a constant is needed
#run print("built at compile time\n");  // a statement: run for its side effects
```

* `#run expr` is a constant of the expression's type. It works anywhere a
  constant does: constant declarations, array sizes, `#if`, `#assert`, `$N`
  arguments, struct member defaults, global initializers. Results can be
  integers, floats, bools, strings, enums, `Type`s, fixed arrays and structs
  (nested, including polymorphic struct instances). Indexing a constant array
  with a runtime index reads a read-only table in the object file.
  Results can also contain memory: array views, dynamic arrays, pointers,
  `Any`s and procedure values (also a whole `Context`). The memory
  they point to is baked into the program as writable globals (one per
  object, so two pointers into it stay consistent, and pointers may form
  cycles, as in a ring of nodes): the items of a view or
  dynamic array, the heap block a pointer points into (the whole
  allocation, so pointer arithmetic within it works) or else the one value,
  and the value of an `Any`. A baked dynamic array owns no memory
  (`allocated` is 0): `array_add` copies the items into new memory, and
  `array_free` / `array_reset` leave them alone. A union is baked as its
  first member that covers all of it. A `*void` must point into memory the
  `#run` code allocated: it shares the object when the result also reaches
  that heap block through a typed pointer, else the block is baked as bytes
  (and pointers stored in it are not followed).
* `#run expr;` as a statement (at top level or in a procedure body) runs
  during compilation and produces no code. Top-level ones run in source order
  after the program's declarations are resolved. `#run { statements }` is
  short for `#run () { statements }();`.
* `#compiler` procedures (`build :: () #compiler { ... }`) only run at
  compile time: in `#run`, `#insert` and `#modify` code and in other
  `#compiler` procedures. Program code that uses one is an error at the use.
  ojay compiles every global procedure it resolves, so a procedure that calls
  a `#compiler` procedure must be `#compiler` itself (as Jai code usually
  is). The procedures of modules `Compiler` and `Program_Print` are all
  `#compiler`.
* The evaluated code can use locals, all statements (`if`, `while`, `for`,
  switches, `defer`, `break`/`continue`), calls (recursion, overloads,
  polymorphic procedures, operators, procedure values), pointers into its own
  memory, fixed arrays, views, dynamic arrays (`array_add`), strings, `New`,
  `alloc`/`free`, and the `Basic` and `Math` built-ins. `print` writes to the
  compiler's standard output.
* Global variables start with their initial values in each `#run`; writes to
  them stay local to that evaluation and do not change the compiled program.
  Except `#no_reset` ones (`table: [256] u8 #no_reset;`, after the type or the
  value): what a `#run` leaves in them becomes their initial value, for the
  next `#run` and in the compiled program, made constant like a `#run` result
  (memory they point to, such as a dynamic array's items, is copied into the
  object file; such an array copies its items when it grows).
* Values are laid out as on the target (sizes, alignment, struct offsets,
  4-byte pointers on ARM and RISC-V), so `size_of`, pointer arithmetic and
  casts agree with the compiled program when cross-compiling.
* Procedures are checked when `#run` first calls them. Polymorphic instances
  that only `#run` needs are not compiled into the object file.
* Errors: calling a `#foreign` procedure, `volatile_load` / `volatile_store`,
  dereferencing a fixed address (memory-mapped registers do not exist at
  compile time), a result with a `*void` that points outside the `#run`
  code's heap, and run-time errors
  (division by zero, out-of-range shifts and float-to-int conversions,
  failed bounds checks, failed `assert`, `exit`, invalid memory accesses).
  The message shows the `#run` site and the call stack of the evaluation.
* Limits: 50 million steps (statements, loop iterations and calls; an
  infinite loop is reported after a few seconds), 20000 nested calls, 256 MB
  of heap and 16 MB of locals.
* The context works as at run time: `#run` code starts with the default
  context, can `push_context`, and can use allocators written in Jai, also
  ones that hand out memory from a buffer of the `#run` code (every access
  is still checked).
* `#run,host expr` (also `#run,host { ... }` and as a statement, at top
  level or in a procedure body) runs with the host's settings instead of the
  target's: `CPU`, `OS` and the layout of the machine the compiler runs on
  (`size_of(*void)` is 8 on x86-64 while the target is the 32-bit Cortex-M33
  or RISC-V).

  ```jai
  HOST_POINTER :: #run,host size_of(*void);  // 8 on an x86-64 host, for any target
  #run,host print("compiled on %\n", OS);
  ```

  * The code is checked a second time, in a separate check of the program:
    the same source files, parsed again, with the host's `CPU` / `OS` and a
    type table laid out for the host's pointer size. Top-level `#if` is
    decided for the host there, so code the host reaches may be different
    code (`#if CPU == .X64 { ... }`). Only what the `#run,host` code reaches
    is checked (and run) there; the program's other top-level `#run` and
    `#assert` do not run again. The host's check is made at the first
    `#run,host` and reused (made again when the program has gained files,
    from `add_build_file` / `add_build_string`).
  * The code sees the declarations of its file and module and what they
    import, not the names local to a procedure or struct around it: a local
    name that the host's check would resolve to another (global) declaration
    is an error, and one with no global of that name is undeclared there.
  * The result comes back by value when the program has the same type:
    integers, floats, bools, strings, enums (by value: the program's enum
    declared at the same place, e.g. `CPU_Tag`), distinct types of these, and
    fixed arrays and structs of them (each member the same name and type on
    both sides: a member whose type `#if` decides differently is an error).
    Pointers, array views, dynamic arrays, `Any`, procedures, `Type`s,
    `Code`, unions, `#place` structs, polymorphic struct instances and types
    the program does not have (declared in a procedure or only for the host)
    are errors at the `#run,host`. The result is a constant like any `#run`
    result (array sizes, `#if`, typed by a declaration's type).
  * Where host and target are the same (`CPU`, `OS` and pointer size, e.g.
    ojay-x86_64 compiling for x86-64 Linux) `#run,host` is exactly `#run`
    (its results can then also be pointers and other memory).
  * `#run,host,stallable` is an error: a message loop reads the messages of
    the target's compilation, so it runs with the target's settings. The
    modifiers can be given in either order (`#run,stallable` must be at top
    level). `#run,host` code cannot add code to the program
    (`add_build_string` / `add_build_file`) or use other workspaces
    (`compiler_create_workspace`, build options).
  * Errors in the host's check or run name the `#run,host` they come from
    (with the host's settings).
* Differences from Jai: `sin`, `pow` and other transcendental functions use
  the host's math library, whose last-bit rounding can differ from the
  target's libm. Jai's exact rules for `#run,host` are not public; the
  choices above (a second check that sees only declarations outside
  procedures, results by value, no `,stallable`) are ojay's. The compiler's
  host is detected when ojay is built (x86-64 / AArch64, Linux / macOS /
  Windows); the `Code` of a `#run,host` (`compiler_get_nodes`) is a
  `#run` directive without the modifier.

### The context and allocators

```jai
Counter :: struct { allocs: int; }
counting :: (mode: Allocator_Mode, size: s64, old_size: s64, old_memory: *void, data: *void) -> *void {
    if mode == .ALLOCATE  (cast(*Counter) data).allocs += 1;
    return default_allocator_proc(mode, size, old_size, old_memory, null);
}

c: Counter;
ctx := context;
ctx.allocator = .{counting, *c};
push_context ctx {
    node := New(Node);          // alloc, New, NewArray, array_add, sprint,
    s := sprint("%", 1);        // to_c_string and free use context.allocator
}
p := alloc(64, Allocator.{counting, *c});   // or an explicit allocator
t := tprint("x = %", 5);                    // temporary storage
reset_temporary_storage();
```

* `Context` has `allocator`, `logger` / `logger_data` (the default logger
  writes the message to stdout, or stderr for `Log_Flags.ERROR`, adding a
  newline), `log_source_identifier`, `temporary_storage`, `thread_index`
  (0 unless the Thread module gives a thread its own), `user_index` and `user_data`, plus the members added with
  `#add_context name: T = default;` (at top level, in any module).
* `context` is the running procedure's context. Assigning to it or its
  members (`context.allocator = a;`) changes that context, which is the
  caller's, as in Jai. `push_context c { ... }` runs the block with a copy
  of `c` and restores the previous context however the block is left: at
  its end, by `break` / `continue`, by `return` (after the block's defers,
  which still see the pushed context), or by a macro's `` `return``.
  `push_allocator(a)` makes `a` the allocator until the end of the calling
  scope.
* `Allocator :: struct { proc: Allocator_Proc; data: *void; }` and
  `Allocator_Proc :: #type (mode: Allocator_Mode, size: s64, old_size: s64,
  old_memory: *void, allocator_data: *void) -> *void`, with modes
  `ALLOCATE`, `RESIZE` (move to a block of `size` bytes, keeping `old_size`
  bytes; `old_memory` may be null), `FREE`, Jai's `STARTUP`, `SHUTDOWN`,
  `THREAD_START`, `THREAD_STOP`, `CREATE_HEAP`, `DESTROY_HEAP`,
  `IS_THIS_YOURS` (whether `old_memory` came from the allocator: non-null
  if so) and `CAPS`, then `FREE_ALL` and (an ojay extension)
  `ALLOCATE_ALIGNED` (see *Struct layout*). An allocator returns null for a
  mode it does not handle; one that switches on the mode with `#complete`
  must list them all.
  `default_allocator_proc` is the runtime's heap. An allocator whose `proc`
  is null means `context.allocator`.
* `CAPS` returns the allocator's `Allocator_Caps` (`enum_flags u64`:
  `MULTIPLE_THREADS`, `FREE`, `ACTUALLY_RESIZE`, `IS_THIS_YOURS`,
  `CREATE_HEAP`, `HINT_I_AM_A_FAST_BUMP_ALLOCATOR`,
  `HINT_I_AM_A_GENERAL_HEAP_ALLOCATOR`,
  `HINT_I_AM_PER_FRAME_TEMPORARY_STORAGE`, `HINT_I_AM_DEBUGGING`) cast to
  `*void`, and stores its name in `(cast(*string) old_memory).*` when
  `old_memory` is not null. `get_capabilities(a) -> Allocator_Caps, string`
  asks for both (`a` with a null proc: `context.allocator`). The default
  heap answers `CAPS` (`"default heap"`: `MULTIPLE_THREADS` (the Thread
  module's threads; not interrupt handlers on bare metal), `FREE`,
  `ACTUALLY_RESIZE`, `CREATE_HEAP`, `HINT_I_AM_A_GENERAL_HEAP_ALLOCATOR`;
  a separate heap answers `"separate heap"` and also `IS_THIS_YOURS`); the
  temporary allocator answers `CAPS` (`"temporary storage"`) and
  `IS_THIS_YOURS` (whether the pointer is in one of its pages).
* Separate heaps: `default_allocator_proc(.CREATE_HEAP, size, 0, region,
  null)` returns the allocator data of a new heap, used as
  `Allocator.{default_allocator_proc, heap}` (with `alloc`, `New`,
  `push_allocator`, a dynamic array's allocator, ...), and
  `default_allocator_proc(.DESTROY_HEAP, 0, 0, null, heap)` frees all of it
  at once (its blocks need not be freed one by one). Without a region the
  heap takes a first chunk of `size` bytes (0: 4 KB on bare metal, 64 KB on
  Linux) from the default heap (on hosted Linux from `malloc`) and grows by
  further chunks from there, each at least as big as the heap so far. With
  `region` (a pointer to `size` bytes, e.g. a global array) the heap
  lives in that memory only, its bookkeeping included (about 200 bytes on
  32-bit targets, 600 on x86-64), and does not grow; a region too small for
  that gives null. Each heap is an instance of the runtime's own allocator
  (see *Bare-metal runtime behaviour*): `free` / `realloc` of a block that
  is not this heap's stops the program, as does running out of memory (the
  message gives the heap's state), and `IS_THIS_YOURS` tells whether a
  pointer is an allocated block of the heap. A separate heap may be shared
  by threads (on Linux it takes a lock). In `#run` code a separate heap is
  a set of blocks of the compile-time heap (a given region is not used).
  Nothing in the compiler or runtime sends `STARTUP` .. `THREAD_STOP`: a
  program sends them to the allocators that need them. The flag values
  and the order of the modes after `FREE` are ojay's, as Jai does not
  publish them.
* A dynamic array (`[..]T`) has an `allocator` member, as in Jai: it takes
  `context.allocator` when it first grows and keeps it, so `array_add`,
  `array_free` and `array_reset` use the allocator its memory came from.
* Temporary storage: `temporary_allocator` hands out memory from 4 KB pages
  (bigger requests get a page of their own) taken from the heap when first
  needed; `FREE` does nothing, and `reset_temporary_storage()` frees it all,
  keeping the first page. `tprint` is `sprint` into temporary storage, and
  `talloc(n)` allocates there. `context.temporary_storage` has the usage and
  its high-water mark.
* `#c_call` and `#foreign` procedures, and procedures marked `#no_context`,
  have no context: using `context`, calling a procedure that needs one, or
  using an allocating built-in in them is an error, except inside a
  `push_context` block. A `#c_call` callback that needs a context either saves
  one beforehand or creates a default-initialized one with `#Context`:
  `ctx: #Context; push_context ctx { ... }` gives a fresh `Context` (default
  allocator, default logger, `#add_context` defaults, and its own stack-backed
  `Temporary_Storage` whose pages are freed automatically when the scope
  exits).
* Lowering: the context is one global pointer, `__ojay_context`, which
  points to a static default `Context` (the default allocator is
  `default_allocator_proc`). It needs no initialization at startup, so the C
  `main` that the object defines is unchanged. `push_context` stores the
  address of its copy there and the old pointer back when the block is left
  (on the same paths as `defer`). Procedures get no hidden parameter. Calls
  cost the same, and Jai procedures, `#c_call` procedures and C functions
  keep the same calling convention. The price is that the context is shared
  by everything that runs, which is fine without threads (with the Thread
  module it is per thread: thread-local on Linux, switched with each task on
  bare metal; under an RTOS it is always per task: thread-local on Zephyr,
  switched by the task-switch hooks on FreeRTOS). An interrupt
  handler runs with the context of the code it interrupted; if it pushes one,
  it restores the pointer before returning.
* The Preload (`src/preload.jai`, compiled into the compiler) declares all
  of this in Jai. A program gets only the parts it uses. A program that uses
  none of it (no `context`, `push_context`, `Allocator`, `tprint`, ...)
  calls the runtime's heap directly. Otherwise the
  allocating built-ins go through `__allocate`, which calls the runtime
  directly when the allocator is the default one and makes an indirect call
  otherwise.
* Differences from Jai: `push_context` always pushes a copy;
  `ALLOCATE_ALIGNED` is ojay's own mode; `print` (which does not allocate)
  is allowed without a context.

### Runtime type information

```jai
describe :: (value: Any) {
    info := value.type;                       // a Type is a pointer to its Type_Info
    if info.type == .STRUCT {
        s := cast(*Type_Info_Struct) info;
        for s.members  print("% : % at %\n", it.name, cast(Type) it.type, it.offset_in_bytes);
    }
}
e := type_info(Color);                        // *Type_Info_Enum
for e.names  print("% = %\n", it, e.values[it_index]);
```

* Every type has a `Type_Info` in the compiled program (only for the types
  a program uses as values: `Any`, `type_of`, `type_info`, `Type`
  constants). A `Type` value points to it: `Type` converts implicitly to
  `*Type_Info`, a `*Type_Info_*` converts to `*Type_Info` and to `Type`, and
  `cast(*Type_Info_Struct) T` / `cast(Type) info` convert explicitly.
  Members of a `Type` value are those of its `Type_Info`
  (`value.type.runtime_size`). `type_info(T)` returns the struct for T's
  kind: `*Type_Info_Integer`, `_Float`, `_Pointer`, `_Array`, `_Struct`,
  `_Enum`, `_Procedure`, `_Variant` (distinct types), `_Overload_Set`,
  `_Polymorphic_Variable`, or `*Type_Info` for the others.
* `Type_Info` has `type` (a `Type_Info_Tag`: `INTEGER`, `FLOAT`, `BOOL`,
  `STRING`, `POINTER`, `PROCEDURE`, `VOID`, `STRUCT`, `ARRAY`,
  `OVERLOAD_SET`, `ANY`, `ENUM`, `POLYMORPHIC_VARIABLE`, `TYPE`, `CODE`,
  `VARIANT`) and `runtime_size`. The others start with
  `using info: Type_Info` and add: `signed` (integers); `pointer_to`;
  `element_type`, `array_type` (an enum of its own: `FIXED`, `VIEW`, `RESIZABLE`) and
  `array_count` (-1 unless fixed); `name`, `members`
  (`Type_Info_Struct_Member`: `name`, `type`, `offset_in_bytes`, `flags`
  (`Type_Info_Struct_Member.Flags`), `notes`), `textual_flags`
  (`Type_Info_Struct.Textual_Flags`: `.UNION`, `.ALIGNED` when a member has
  `#align`), `initializer` (a procedure that sets a value to the struct's
  defaults, null when those are all zeros), `notes`, and for an instance of
  a polymorphic struct `polymorph_source_struct` (a `Type_Info_Struct` for
  the polymorphic struct itself, the same for all its instances: its name,
  notes and members; a member type that uses the parameters is described as
  `type_of` describes a polymorphic procedure, so `next: *T` is `*$T` with
  `T` a `Type_Info_Polymorphic_Variable`, `[4] T`, `[] T` and `(T, int) -> *T`
  are built around it, and other patterns (`[N] T` with a value parameter
  `N`, `Box(T)`) are one variable named as written; members without a
  written type (`x := N;`), and those that do not use the parameters, have
  the instance's types; offsets are -1, as they depend on the parameters;
  the struct's constants are listed as in an instance, flag `CONSTANT`,
  with typed constants (`EMPTY : T : 0;`) and procedures (`make :: (x: T)
  -> Ring(T, N)`, from their parameter and return types) described the same
  way, untyped ones with the instance's type and type constants as `Type`;
  a constant that uses the parameters (`SIZE :: N * 2;`) counts as one, so
  `items: [SIZE] T` is the variable `[SIZE]T`), `specified_parameters` (members: each parameter's name, type,
  `Type` for a type parameter, and its value's offset in
  `constant_storage`) and `constant_storage` (the values), for structs and
  unions; notes are written `x: int @Min1 @Max10;` (members) and `S ::
  struct @Serializable { ... }` (structs), and listed without the `@`; the members include the struct's constants in
  declaration order, with flag `CONSTANT`, offset 0 and the constant's type
  (`Type` for a type constant, the procedure type for a procedure; untyped
  numbers as `s64` / `float32`; polymorphic procedures and structs are not
  listed), and members that overlap (`#place`) have the same offsets; `name`,
  `internal_type`, `enum_type_flags` (`Type_Info_Enum.Enum_Type_Flags`:
  `.FLAGS`), `names`, `values` and `notes` (`E :: enum u8 @Palette { ... }`)
  for enums, and `member_notes` (an ojay addition: each member's notes,
  `RED @Primary;` or `GREEN :: 5 @Primary;`, as a `[] string` per member
  parallel to `names`; an empty array when no member has notes);
  `argument_types`, `return_types` and `procedure_flags`
  (`Type_Info_Procedure.Flags`: `IS_C_CALL`, `HAS_VARARGS`) for procedure
  types; `name` and `variant_of` (the base type's Type_Info) and
  `variant_flags` (`Type_Info_Variant.Flags`: `.ISA` for `#type,isa`)
  for distinct types (`Type_Info_Variant`, tag
  `VARIANT`, with the base's `runtime_size`). Generic code follows
  `variant_of` to reach the base's kind; `print` does, and prints the name as
  the type. The declarations are in `src/core.jai`; as in Jai, the enums of
  the members are declared inside the structs.
* `type_of(f)` where `f` names several procedures is an overload set
  (`Type_Info_Overload_Set`: `entries`, the procedures' types in
  declaration order, polymorphic ones included). For a polymorphic
  procedure it is the procedure's type, with its type variables as
  `Type_Info_Polymorphic_Variable` (`name`): `g :: (x: $T, ys: [] T) -> T`
  has type `($T, []$T) -> $T`. A pattern not made of the variables with
  pointers, arrays and procedure types (`Table($K, $V)`, `[N] $T` with a
  compile-time `$N`) is one variable, named as written. These types only
  describe: no variable or parameter can have one, and their
  `runtime_size` is 0. (A call or an assignment to a procedure type still
  picks one procedure, as before.)
* `print` reads the same tables, so they are one copy per type in
  read-only data.
* Under `#run` the same structs are laid out in compile-time memory when
  first accessed, for the target's pointer size. A `#run` result that
  points to a Type_Info (`info :: #run type_info(T);`) becomes a pointer to
  the compiled program's Type_Info of that type. Reading past the end of
  the actual `Type_Info_*` struct (a `Type_Info` cast to the wrong kind) is
  an error.
* Differences from Jai: a distinct type is a
  `Type_Info_Variant` with `name` and `variant_of` (as Jai code uses them)
  and ojay's own `variant_flags`: Jai's full declaration is not public, so
  any further members it has are not reproduced; `ANONYMOUS` (0x100) marks
  anonymous struct and union members; and `Any.type` has type `Type`, which
  converts to `*Type_Info` as needed.

### Metaprogramming

```jai
// #insert: code made by #run (a string) or written with #code
unrolled :: (n: int) -> string { ... }   // "total += v[0]; total += v[1]; ..."
sum4 :: (v: [4]int) -> int { total := 0; #insert #run unrolled(4); return total; }
Vec :: struct { #insert #run "x, y, z: float;"; }

// #expand: inlined at each call; backticks reach the caller's scope
each_even :: (arr: []int, body: Code) #expand {
    `elem := 0;
    for arr  if it % 2 == 0 { `elem = it; #insert body; }
}
each_even(values, #code { total += elem; });

// #modify: runs when a polymorphic procedure is instantiated
add :: (a: $T, b: T) -> T #modify { if T == s16  T = s64; return true; } { return a + b; }
```

* `#code expr`, `#code { statements }` and `#code` of one bare statement
  (`#code counter += 1;`, `#code n := 3;`, `#code if x print("x");`) are
  constants of type `Code`: the syntax stays unchecked until it is inserted. A `Code` value can be a
  constant, an argument (of a macro, or a `$`-baked parameter, which gives
  each piece of code its own instance) or passed through `#run`; it cannot be
  printed or converted to `Any`.
* `#insert x;` takes a `Code` or string constant (typically `#insert #run
  f();`). Each use checks a fresh copy. As a statement, the code is checked
  in the current scope, so its declarations are visible after the `#insert`;
  as an expression (`x := #insert "a * 2";`) it replaces the expression. It
  also works at top level (declarations, evaluated once the unit's own
  declarations are known) and in struct bodies (members, also in polymorphic
  structs). Strings are parsed as source text; errors in them point into a
  file named `<inserted at file.jai:LINE>`, followed by the `#insert` site.
  `#insert (remove = ..., break = ..., continue = ...) body;` (in a
  `for_expansion`) gives the code that `remove it`, `break` and `continue`
  of the loop in the inserted body run instead (see `for_expansion`
  below). `#insert -> string { body }` is short for `#insert #run () -> string {
  body }();` (also `-> Code`); in a polymorphic procedure or struct the
  body sees the compile-time parameters (`for 1..N ...`).
* `name :: (params) -> T #expand { ... }` is a macro: every call inlines a
  copy of the body. Parameters become locals of the caller, evaluated once,
  in order; `Code` parameters stay constants, so `#insert body;` works on
  them. Names in the body mean what they mean where the macro is declared;
  `` `x`` reads, assigns or calls a name of the caller's scope, and
  `` `x := v;`` declares one there: at the top level of the body in the
  caller's scope; nested in the body (e.g. in its loop, as a `for_expansion`
  does) in that block, where `Code` from the caller inserted inside the block
  sees it. A
  plain `return v;` ends the expansion with value `v` (a macro can return
  several values, `-> int, int`, used like a procedure's: `q, r :=
  divmod(17, 5);`); `` `return`` returns
  from the caller, which for a macro expanded by another macro is that
  macro's expansion. `` `defer`` (at the top level of the body) defers to
  the end of the caller's scope. `break` and `continue` work on the caller's
  loops, and in inserted code on the innermost loop (the macro's own, as in a
  `for_expansion`). `` `break`` and `` `continue`` in the body (also inside
  the macro's own loops) break or continue the caller's innermost loop
  around the call. Macros can call macros; a compile-time parameter with
  `#if` ends recursion, and an expansion more than 100 levels deep is an
  error. Macros work in `#run` code too. Like polymorphic procedures, a
  macro's body is only checked where it is expanded.
* `Code` given to a macro is checked where it was written: it sees the
  caller's variables (and the backtick declarations the macro made there),
  and its `return` and backtick names are the caller's.
* `#modify { ... }` on a polymorphic procedure runs (in the interpreter)
  each time a call infers new bindings, with the type variables as `Type`
  variables. It returns a `bool`, optionally with a message
  (`return false, "why";`): `false` rejects the candidate, so overload
  resolution tries the others, and the message appears in the error.
  Assigning a type variable (`T = s64;`) changes the instance. Compile-time
  values (`$N`) are constants in it. A polymorphic struct can have one too,
  between its parameters and its body (`Acc :: struct ($T: Type) #modify {
  ... } { total: T; }`): it runs for each new set of parameters, can reject
  them (an error at the use), and `T = s64;` makes `Acc(u8)` the same type
  as `Acc(s64)`.
* `#procedure_of_call(f(args))` is the procedure the call would call, as a
  constant procedure value, without calling it: the overload it picks, or
  the polymorphic instance it makes (with its compile-time arguments baked
  in, so `#procedure_of_call(scaled(3, 0))` of `scaled :: ($K: int, x: int)`
  is a `(s64) -> s64`). The arguments are typechecked but not evaluated;
  default arguments are not part of the value. It works in `#run` code too
  (`#run #procedure_of_call(square(2))(12)`). Macros, built-ins and
  procedure values are errors.
* `code := #caller_code` as a parameter's default value (of type `Code`):
  each call that leaves the argument out passes the call itself as Code,
  meaning what it means where the call is. With an `#expand` macro, that
  gives assertion-style macros their call's text:
  `check :: (ok: bool, code := #caller_code) #expand { if !ok print("failed: %\n",
  #run expression_to_string(compiler_get_nodes(code))); }`.
* Source locations: `Source_Code_Location` (`fully_pathed_filename`,
  `line_number`, `character_number`) is visible everywhere.
  `#location(x)` is a constant for where `x` is declared: a procedure (the
  first of an overload set), variable, constant, type or module member
  (`Math.clamp`); any other expression gives where that expression starts.
  Built-ins (`int`, `print`, `array_add`) have no location and are an error.
  `loc := #caller_location` is only allowed as a parameter's default value
  (of type `Source_Code_Location`): each call that leaves the argument out
  passes the location of the call (the callee's first character), which
  works with named arguments, overloads, `#run` and macros. The location is
  an ordinary argument, so a polymorphic procedure gets no instance per call
  site. A call through a procedure value has no defaults and must pass the
  location (`p(#location(x))` or any `Source_Code_Location`). Locations are
  where the call is written: a call in a macro body or a `for_expansion`
  reports the macro's line, a call in a body or `#code` the caller wrote
  reports that line, and text inserted from a string (which has no file of
  its own) reports the `#insert`. Files have an absolute path (diagnostics
  and `#file` keep the path as given); the embedded modules report their
  names, `<Basic>`, `<Math>`, `<preload>` and `<core>`. Both are constants,
  usable in `#run` code and as `#run` results.
* `for` over a value that is not an array or range calls the `#expand`
  macro `for_expansion(value, body, flags)`, as in Jai:

  ```jai
  for_expansion :: (list: *List($T), body: Code, flags: For_Flags) #expand {
      i := 0;
      while i < list.count {
          defer i += 1;
          #if flags & .POINTER  `it := *list.items[i];
          else                  `it := list.items[i];
          `it_index := i;
          #insert (remove = { list.items[i] = list.items[list.count - 1]; list.count -= 1; i -= 1; }) body;
      }
  }
  for list  print("% ", it);
  for x, i: list  if x == 0  remove x;
  ```

  The body is the `Code`; `flags` (`For_Flags`: `POINTER` for `for *`,
  `REVERSE` for `for <`) is a constant, so `#if` can test it. A first
  parameter that takes a pointer gets the value's address (when an overload
  takes one). The loop has its own scope, where the macro's `` `it`` and
  `` `it_index`` are declared; with `for x, i:` they are named `x` and `i`.
  `break`, `continue` and `return` in the body work as in other inserted
  code, `break x` leaves the loop named `x`, and `continue x` continues the
  macro's loop around the `#insert body;` of loop `x` (running the defers on
  the way). `remove it` in the body runs
  the `remove` code of the `#insert (remove = { ... }) body;` that inserted
  it, in the macro's scope; without one it is an error. In the same way
  `#insert (break = ..., continue = ...) body;` replaces a `break` or
  `continue` of the loop in the body (not inside a loop of the body's own;
  `break x` / `continue x` naming the loop's iterator too) with the given
  code, checked and run in the macro's scope: `break = { found = i; break; }`,
  `continue = skipped += 1` (the body goes on after it), `break = break
  outer` (a loop of the macro). Each option's value is a block or one
  statement without its `;`, the options are separated by commas and each
  may be given once; any other name is an error.
* `remove it` (or `remove x` for a named iterator) in a `for` over a dynamic
  array or view (a variable) removes the current element by moving the last
  one into its place, as in Jai: the count shrinks, and going forward the
  moved element is visited next. Such a loop reads the array's count and
  data again on every iteration.
* `#if` takes a constant bool, number or enum (`#if flags & .REVERSE`).
* A `Code` parameter takes the expression written as code: `check(x > 0)`
  passes `#code x > 0` when `check :: (c: Code) #expand`. (When the callee is
  one procedure or macro rather than an overload set.)
* `#insert,scope() code` checks the code at the `#insert` (a macro's locals
  are visible to it) with the names where it was written behind those;
  `#insert,scope(target) code` checks it where Code constant `target` was
  written (`here :: #code 0;` in a macro: the macro's scope).
* Code as data (`#import "Compiler"`): `compiler_get_nodes(code)` returns
  the root `*Code_Node` and all the nodes (each before the nodes inside it);
  `compiler_get_code(root)` makes a `Code` value of a node tree (changed, or
  built with `New(Code_Ident)` etc. with their `kind` set), which `#insert`
  takes. The nodes are Jai's: `Code_Literal` (`value_type`, `_s64`,
  `_float64`, `_string`; `.STRUCT` with `struct_literal_info`
  (`type_expression`, `arguments`) for `T.{a, y = b}` and `.ARRAY` with
  `array_literal_info` (`element_type`, `array_members`) for `T.[a, b]`),
  `Code_Ident` (`name`, `resolved_declaration`; polymorphic names `$T`
  have `ident_flags` `.POLYMORPHIC`, `$T/X` its `constraint` X, and `$T/interface
  X` also `.INTERFACE`),
  `Code_Unary_Operator` / `Code_Binary_Operator` (`operator_type`: the
  character for one-character operators, else `Operator_Type`; member
  access is `.` and assignments `=`, `+=` ... are binary operators),
  `Code_Procedure_Call` (`procedure_expression`, `arguments_unsorted`:
  `Code_Argument`s), `Code_Cast`, `Code_Array_Subscript`,
  `Code_If_Expression`, `Code_Block` (`statements`), `Code_Declaration`
  (`name`, `type_inst`, `expression`, `flags`), `Code_If` (also a switch,
  `if x == { case ...; }`: `if_flags` `.SWITCH` (and `.COMPLETE`), with a
  `then_block` of `Code_Case`s: `condition` (null for `case;`),
  `more_conditions` for `case a, b;`, `then_block`, `owning_if`, `flags`
  `.THROUGH`), `Code_While`, `Code_For`, `Code_Return`,
  `Code_Break_Continue`, `Code_Defer`, `Code_Directive` (`name`,
  `expression`: `#run`, `#insert`, `#code`, `#location`, `#exists`,
  `#procedure_of_call`, `#bake_arguments`, `#bake_constants`,
  `#type,distinct` / `isa`, `#caller_location`, `#procedure_name`, `#this`;
  `#import "M"` (`B :: #import "Basic";`, or as a statement), `#load "f"`,
  `#library "l"` and `#system_library "l"` with the name as a string
  `Code_Literal`, which `compiler_get_code` keeps only as it was, since
  modules and files are loaded before compile time; `#run,host` and
  `#run,stallable` have the ojay `directive_flags` `.HOST` / `.STALLABLE`;
  every `#insert` is a `Code_Directive_Insert`, whose `remove_block`,
  `break_block` and `continue_block` are the options of `#insert (remove =
  ..., break = ..., continue = ...) body;`, and `#assert cond, "message";` a
  `Code_Directive_Assert` with its `message`), `Code_Type_Instantiation`
  for the type expressions other than names (`inst_flags` `.POINTER` with
  `pointer_to`, `.ARRAY_VIEW` / `.ARRAY_FIXED` / `.ARRAY_DYNAMIC` with
  `array_element_type` and `array_dimension`, `.PROCEDURE` (and `.C_CALL`)
  with `argument_types`, `return_types` and `variadic_index`; `result` is
  the type it denotes) and `Code_Procedure_Header` for procedure literals
  (`name`, `procedure_flags` `.POLYMORPHIC` / `.MACRO` / `.FOREIGN` /
  `.C_CALL` / `.COMPILER`, `arguments` and `returns` as `Code_Declaration`s
  (an argument's `flags` say `.USING`, `.VARARGS`, `.BAKED` for `$x`,
  `.AUTO_BAKED` for `$$x`; its default value is the `expression`) and
  `body_or_null`, a `Code_Procedure_Body` with its `header` and `block`;
  a short lambda `(x) => x * 2` (also `x => x * 2`) has the ojay flag `.SHORT_LAMBDA` and a body
  whose block is one `Code_Return` of the expression, and its arguments may
  have neither `type_inst` nor `expression`; `#insert -> string { ... }` is
  an `#insert` whose expression is a header with the ojay flag
  `.INSERT_GENERATOR`: no arguments, the result type, the body; `#no_call`
  and `#entry_point` set `.NO_CALL` and `.ENTRY_POINT`),
  `Code_Struct` for `struct { ... }` / `union { ... }` (`block`: the
  members, as `Code_Declaration`s with `.IS_CONSTANT` for constants,
  `.USING` for `using` members and their `notes`; `arguments_block`: a
  polymorphic struct's parameters; `struct_flags` `.UNION`, `notes`,
  `defined_type`), `Code_Enum` for `enum` / `enum_flags` (`internal_type`,
  `enum_type_flags` `.FLAGS`, `notes`, `defined_type`, and a `block` of
  `Code_Declaration`s: each member's name, the value written as
  `expression`, its notes), `#if` as a `Code_If` with the ojay flag
  `.STATIC` (its branches are `Code_Block`s, which open no scope there;
  `else #if` is an `else_block` holding the next `Code_If`), `Code_Using`
  for `using x;` (`using x := ...;` is a `Code_Declaration` with `.USING`),
  `Code_Push_Context` (`context_expression`, `block`),
  `Code_Compound_Declaration` for declarations of several names (`a, b :=
  1, 2;`, `q, r := divide(7, 2);`, `x, y: float;`: `members`, a
  `Code_Declaration` per name with its own `type`, and
  `comma_separated_assignment`, a `Code_Comma_Separated_Arguments` of the
  values written; identifiers that name a member resolve to it), parallel
  assignments (`a, b = b, a;`: a `Code_Binary_Operator` `=` whose `left`
  and `right` are `Code_Comma_Separated_Arguments`), `..x` arguments (a
  `Code_Unary_Operator` with `Operator_Type.SPREAD`, only as an argument),
  `Code_Remove` (`remove it;`: `name`), `Code_Asm` (`#asm { ... }`: `text`,
  the instructions as written) and backtick names (`` `x ``, `` `x := 1; ``,
  `` `return ``, `` `break ``, `` `continue ``, `` `defer ``: the ojay
  `node_flags` `.BACKTICK`). Struct members can be `Code_Declaration`s with
  `.AS` (`#as`) and `alignment` (`#align N`), anonymous members (`union {
  ... }`: a `Code_Declaration` without a name whose `type_inst` is the
  `Code_Struct`), `Code_Compound_Declaration`s (`x, y: float;`) and
  `Code_Directive`s `#place m;` (named `"place"`, `expression` the
  `Code_Ident` `m`) and `#insert x;`.
  What the nodes do not show (`#foreign`'s library, `#modify`,
  `#program_export`, ...) `compiler_get_code` takes from the procedure or
  struct the header was made from. Every kind of syntax has a node type;
  `.OTHER` (an ojay kind) is what a node made with `New(Code_Node)` and no
  kind has, which `compiler_get_code` refuses.
  `get_children(node)` lists a node's children. The nodes are typechecked
  where the code was written: each has its `type` (constants their default
  type: `s64`, `float32`), and an identifier's `resolved_declaration` is the
  `Code_Declaration` of what it names (a local, a global, a procedure,
  another module's declaration, or a declaration in the code itself; null
  for built-in names), so a macro can look at its argument's type
  (`compiler_get_nodes(c).type`). Each statement of a block is checked on
  its own; one that does not check there (it uses names a macro declares
  in its caller, or undeclared ones) leaves its nodes with a null `type`.
  Checking the code there runs nothing and generates nothing; the code
  itself is checked again where it is inserted.
  `#import "Program_Print"`: `print_expression(builder,
  node)` and `expression_to_string(node)` turn nodes back into source text
  (with only the parentheses needed), as in the classic assert that prints
  its condition.
* The message loop: a top-level `#run,stallable` (`#run,stallable { ... }`)
  runs once the program's declarations are resolved, before procedure bodies
  are checked. With `compiler_begin_intercept(get_current_workspace())` it
  gets messages from `compiler_wait_for_message()`, in this order:
  * `.IMPORT` (`Message_Import`: `module_name`, `fully_pathed_filename`)
    for each imported module and `.FILE` (`Message_File`:
    `fully_pathed_filename`, `enclosing_import`, null for the main program's
    files) for each file of the program and the modules (the modules that
    come with ojay are named `<Basic>` etc.), then `.PHASE`
    `ALL_SOURCE_CODE_PARSED`;
  * `.TYPECHECKED` (`Message_Typechecked`): `declarations`,
    `Typechecked(Code_Declaration)`s: the top-level declarations of the main
    program and of the modules it imports, with `type`, `notes` (procedure
    notes, `test :: () @test { }`, and struct notes), `enclosing_load` (its
    file's `Message_File`, whose `enclosing_import` tells a module's
    declarations from the program's; null for the built-in modules Basic,
    Math and Hardware) and as `expression` a `Code_Procedure_Header` (with
    its `arguments` and `returns`), a `Code_Struct` (`defined_type:
    *Type_Info_Struct`) or the value, as typechecked nodes; and
    `procedure_bodies`, `Typechecked(Code_Procedure_Body)`s: each procedure
    body checked since the previous message (the program's, its modules'
    that are used, polymorphic instances, and the compile-time ones), with
    its `header` (the same node as the declaration's, now with
    `body_or_null` set; `enclosing_load` on the header and the body) and
    its `block` as typechecked nodes, in which the parameters resolve to the
    header's `arguments`. Then `.PHASE` `TYPECHECKED_ALL_WE_CAN`. Each round
    checks the bodies whose names are all declared; a body that uses a name
    the message loop has not added yet waits for it, and the bodies still
    waiting when a round adds nothing are checked then (and reported, with
    another `TYPECHECKED_ALL_WE_CAN`).
    `add_build_string(source)` adds top-level code to the program, and
    `add_build_file(path)` a file (relative to the file of the call); either
    is compiled before the next message and reported in the next `.IMPORT`s
    (for the modules it imports that were not imported yet), `.FILE`s (its
    `<build string N from ...>` file, or the file and what it `#load`s) and
    `.TYPECHECKED`, so procedure bodies can use what a metaprogram generates
    (a test runner for the `@test` procedures, a serializer per
    `@serialize` struct). Both also work in a plain top-level `#run`: the
    code is compiled right after that `#run`. Their `#import` and `#load`
    work as in any file (a build string's are relative to the main
    program's directory); a module that adds to the `Context`
    (`#add_context`) can only be imported that way before the context is
    first used;
  * once a round adds nothing: the rest of the program is checked and its
    code generated, `.PHASE` `ALL_TARGET_CODE_BUILT`; then
    `PRE_WRITE_EXECUTABLE` and, after the output file is written,
    `POST_WRITE_EXECUTABLE` (`executable_name`: the output file, an object
    file since ojay does not link; `executable_write_failed`); then
    `.COMPLETE` (repeated if asked again). `add_build_string` after
    `ALL_TARGET_CODE_BUILT` is an error.

  A loop that stops reading early leaves the rest to the compiler, which
  then generates and writes the program as usual. Difference from Jai: a
  message loop cannot be `#run,host` (see *Compile-time execution*).
* Workspaces: `compiler_create_workspace(name)` (in any compile-time code)
  makes another program, which `add_build_string(source, w)` and
  `add_build_file(path, w)` fill (a relative path is relative to the file
  of the call; `#load` / `#import` in a build string are relative to the
  main program's directory). After the current program's object file is
  written, the compiler compiles each workspace that something was added to
  into an object file of its own, with the same target and options:
  `get_build_options(w)` / `set_build_options(options, w)` give its
  `Build_Options` `output_executable_name` (the name without the extension;
  default `<main object>_workspace<N>`) and `output_path` (default: the
  main object's directory). The compiler still only writes object files;
  linking them together is up to the build. `get_current_workspace()` is 1
  for the program on the command line and the workspace's number inside
  one (which can have its own message loop). An error in a workspace is
  reported with the place that created it.
* Intercepting a workspace from the program that made it: after
  `compiler_begin_intercept(w)` (from any compile-time code, typically a
  plain `#run`, as in Jai's build programs), `compiler_wait_for_message()`
  gives workspace `w`'s messages (`message.workspace` is `w`), in the order
  described above, while `w` is compiled: the first message starts its
  compilation, and each one after that continues it. `add_build_string(s,
  w)` and `add_build_file(path, w)` add code to it, compiled before its
  next message, so a metaprogram can generate code from the declarations
  of the program it builds. `w` is still compiled into its own object file
  (`PRE_WRITE_EXECUTABLE` / `POST_WRITE_EXECUTABLE` give its name). Its
  messages point to the compiler's own data: its `Type_Info`s are the ones
  the metaprogram sees (`proc.argument_types[0] == type_info(s32)`), and
  its `Code_Node`s work like the current workspace's. A loop that ends
  early (`compiler_end_intercept`) leaves the rest to the compiler, which
  finishes `w` after the current program, with what was added meanwhile.
  An error in `w` stops the compilation (reported with the place that made
  `w`). `w` cannot have a message loop of its own then, and its build
  options must be set before its first message.
* Several workspaces can be intercepted at once: several made with
  `compiler_create_workspace`, and with them the current one in a
  `#run,stallable`. `compiler_wait_for_message()` then takes turns among
  them, one message of each in the order `compiler_begin_intercept` named
  them (`message.workspace` says whose), so their compilations go on side by
  side and code added to one (`add_build_string(s, w)`) is compiled before
  that one's next message. A workspace that gave its `.COMPLETE` gives no
  more; once all of them have, `.COMPLETE` comes again, so a loop counts the
  `.COMPLETE`s to know when to stop. `compiler_end_intercept(w)` takes one
  out of the turns.

  ```jai
  #run {
      w := compiler_create_workspace("Target");
      compiler_begin_intercept(w);
      add_build_file("main.jai", w);
      while true {
          message := compiler_wait_for_message();
          if message.kind == .TYPECHECKED { ... add_build_string(generated, w); ... }
          if message.kind == .COMPLETE  break;
      }
      compiler_end_intercept(w);
  }
  ```

  ```jai
  #run {
      w := compiler_create_workspace("Library");
      options := get_build_options(w);
      options.output_executable_name = "library";   // -> library.o next to the main object
      set_build_options(options, w);
      add_build_file("library_part.jai", w);
      add_build_string("square :: (x: s32) -> s32 #c_call #program_export \"square\" { return x * x; }", w);
  }
  ```
* Differences from Jai: `assert` is a built-in rather than a macro; the embedded modules report names rather than
  paths. A string inserted inside a macro
  resolves names in the macro's scope (the insertion point), while inserted
  `Code` follows the rules above.

## Examples

`examples/` holds programs for the boards, built with CMake (compile with
the ojay compiler of each target, then link with the platform's linker,
the same commands as in *Linking*):

```sh
cmake -S examples -B examples/build -G Ninja   # -DOJAY=<ojay build or install prefix>
ninja -C examples/build                        # all examples, for each board they support
ninja -C examples/build run-timer_irq-mcxn947  # build, then run on the attached board
```

Each example has targets per board: `<name>-linux`, `<name>-mcxn947` and
`<name>-esp32c6` build `<name>`, `<name>-mcxn947.elf` and
`<name>-esp32c6.elf`; `run-<name>-<board>` runs one (on the board through
`tools/run_mcxn947.py --flash` / `tools/run_esp32c6.py`, which loads it into
SRAM); `flash-<name>-mcxn947` programs it and resets the board, so it runs
without a debugger (console on the MCU-Link's virtual COM port);
`flash-<name>-esp32c6` writes `<name>-esp32c6-app.bin` (made by
`<name>-esp32c6-app`) to the ESP-IDF application partition at 0x10000.
`-DOJAY_MCXN947_IMAGE=ram` links the MCX N947 images for SRAM instead of
flash; their `run-` targets then leave the flash alone. Boards whose
toolchain is missing are skipped.

| Example         | Boards                   | What it shows |
|-----------------|--------------------------|---------------|
| `hello`         | Linux, MCX N947, ESP32-C6 | a tour of the language |
| `blink`         | MCX N947                 | the red LED from registers written by hand, timed by polling SysTick |
| `timer_irq`     | MCX N947                 | a `#c_call` procedure as an interrupt handler: the vector table copied to a `#align 256` global and VTOR pointed at it, the MRT timer interrupting 1000 times a second, `#asm` (`cpsie`, `dsb`/`isb`, `wfi`), and the timer's count compared with the runtime's clock |
| `breathe`       | MCX N947                 | the RGB LED fading through the colours by software PWM from the timer interrupt (12800 a second), with a gamma-corrected brightness curve computed by `#run` (Math's `cos` and `pow` at compile time) into a constant table, checked by `#assert` and previewed in the build log |
| `rgb_threads`   | MCX N947                 | the Thread module on bare metal: a thread per LED colour and a busy one counting primes, first cooperative, then with 1 ms time slices (the blinkers' worst lateness drops from about 35 ms to 0), with a Mutex and a Semaphore |
| `chip_info`     | Linux, MCX N947, ESP32-C6 | each CPU identified through `#asm` (`cpuid`, `mrs` of CONTROL/PRIMASK/MSP/MSPLIM, `csrr` of the machine ID CSRs) and each chip through its ID registers (the MCX N947's SYSCON IDs, the ESP32-C6's MAC from eFuse), a CRC-32 table made by `#run` and checked by `#assert` while compiling, `#run,host` |
| `monitor`       | Linux, MCX N947, ESP32-C6 | an interactive console (the Console and String modules): `peek` / `poke` registers, `led`, `uptime`, `sum`, `quit`; `echo on` for serial terminals |
| `sdl3_2d`       | Linux (`sdl3`)           | SDL3 window + 2D renderer, keyboard/event loop, `#Context` inside an SDL `#c_call` log callback (`--frames N` for headless runs) |
| `sdl3_gl`       | Linux (`sdl3`)           | SDL3 + OpenGL 3.3 Core Profile: `gl_load(SDL_GL_GetProcAddress)`, GLSL shaders, VAO/VBO, rotating triangle with `Math`'s `Quaternion` and `Matrix4` |
| `sdl3_vulkan`   | Linux (`sdl3`, `vulkan`) | SDL3 + dynamic Vulkan (`LINK_VULKAN = false`, zero link-time dependency on `libvulkan`), `SDL_Vulkan_CreateSurface`, physical device and queue-family inspection (`--headless` supported) |
| `freetype_ascii`| Linux (`freetype2`)      | FreeType 2 TrueType/OpenType glyph rasterization rendered as terminal ASCII art |
| `rtos/freertos`, `rtos/zephyr` | MCX N947, under FreeRTOS / Zephyr | Jai in an RTOS application (the same `rtos/app.jai` in both): Jai's `main` as the application's, Jai calling the RTOS (`xTaskCreate`, `vTaskDelay`, `printk`, ...) and the C side, a C task calling `#program_export` procedures, the Thread module over RTOS tasks (an LED thread per colour, a Mutex, a Semaphore), and two threads checking that each task keeps its own context while the RTOS switches between them every millisecond; exits 0 when every check passed |

The RTOS examples are CMake projects of their own (a FreeRTOS application
with its startup code, `FreeRTOSConfig.h` and a linker script, which fetches
the FreeRTOS kernel; a Zephyr application with the ojay module), built by
`examples/CMakeLists.txt` as external projects: targets
`rtos_freertos-mcxn947` and `rtos_zephyr-mcxn947`, with `run-` (program, run,
show the console: `tools/run_mcxn947.py --flash --uart`) and `flash-`
targets. `-DFREERTOS_KERNEL_PATH=` gives a FreeRTOS-Kernel checkout instead
of fetching one; `-DZEPHYR_BASE=` a Zephyr tree (default `$ZEPHYR_BASE`, else
`~/zephyrproject/zephyr`; without one the Zephyr example is skipped) and
`-DZEPHYR_PYTHON=` the Python with Zephyr's packages (default: the
workspace's `.venv`). Without the Zephyr SDK, Zephyr builds with
`arm-none-eabi-gcc` (`ZEPHYR_TOOLCHAIN_VARIANT=cross-compile`). Each also
builds on its own:

```sh
cmake -S examples/rtos/freertos -B build-freertos -G Ninja && ninja -C build-freertos run
west build -b frdm_mcxn947/mcxn947/cpu0 examples/rtos/zephyr      # (-- -DOJAY=<ojay build or prefix>)
tools/run_mcxn947.py --flash --uart build/zephyr/zephyr.elf
```

`frdm_mcxn947.jai` is the FRDM-MCXN947 support the MCX examples `#load`: the
LED pins, peripheral clocks and resets, the NVIC, the RAM vector table
(`set_interrupt_handler`) and the MRT. Interrupt handlers are `#c_call`
procedures (the Cortex-M saves the caller-saved registers on exception
entry); they have no context, so what they call must be `#c_call` too
(`read`, `write`, `led_set`, `led_toggle`, `mrt_acknowledge`). On the board
the MRT's clock and the core clock (SysTick) were found to differ by 0.1% to
1% depending on how the program was started.

## Layout

```
src/        compiler: lexer, parser, sema (types/checking), interp (#run), codegen (LLVM),
            abi (C calling conventions), driver; main_lsp.cpp: the language server (ojay-lsp)
modules/    shipped on-disk Linux modules (Dynamic_Library, SDL3, GL, GLES3, EGL, Vulkan,
            Wayland, X11, FreeType), staged to lib/ojay/modules/
runtime/    C runtime (printing, allocation, startup) and board linker scripts; rtos/: the RTOS
            glue and the Zephyr module; cmake/ojay.cmake: ojay_target_jai for C projects
tools/      development tools: running images on the MCX N947, the ESP32-C6 and QEMU mps2-an505,
            converting SVD/CMSIS files (regs2jai.py) and C headers (c2jai.py, gen_modules.py)
            to Jai, checking the C ABI against clang (check_c_abi.py)
packaging/  arch/PKGBUILD: the Arch Linux package
editors/    vscode/: the VS Code extension (grammar, language client for ojay-lsp)
tests/      run tests (programs + expected output, optionally a C file linked in), error tests,
            regs2jai/ and c2jai/ generator tests, install/ (a find_package(ojay) project built
            against an install), lsp/ (a client testing ojay-lsp)
cmake/      ojayConfig.cmake (the CMake package)
examples/   programs for the boards, with their CMake build (see *Examples*)
```
