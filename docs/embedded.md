# Bare-Metal and Embedded Targets

## Bare-Metal Runtime Behaviour

* **Startup and vector table**: The runtime provides the vector table and reset
  handler (FPU enable, `.data` copy, `.bss` clear, then `main`). On the MCX N947
  (its board scripts define `__ojay_board_mcxn947`) the reset handler first
  turns the SRAM's ECC off, as NXP's startup code does: with it on, part of the
  SRAM holds the ECC bits of the rest, so a program using all 256 KB saw writes
  to one place change another.
* **Cortex-M33 stack limits**: The reset handler sets `MSPLIM` to the bottom of
  the main stack, and the `Thread` module sets it to each thread's stack, so a
  stack overflow faults (`"stack overflow"` on stderr, exit status 134) instead
  of overwriting the heap. The RISC-V runtime has no such check for the main
  stack.
* **Heap allocator**: The heap is the RAM between `.bss` and the stack
  (`STACK_SIZE` in the board script); on the MCX N947 RAM image that is about
  110 KB. `free` and `realloc` give memory back: the allocator keeps free blocks
  in power-of-two size classes with boundary tags (a request searches its own
  class first fit, then takes any block of a larger class, so it never walks
  past many small free blocks). Freed blocks are merged with free neighbours
  immediately, `realloc` grows into a free successor or shrinks in place, and
  blocks are 8-byte aligned with 8 bytes of overhead each (16 and 16 on 64-bit).
  The freestanding x86-64 runtime uses the same allocator over `mmap`ed chunks;
  hosted Linux uses libc's `malloc`. Separate heaps (`CREATE_HEAP`; see
  [Context and Allocators](context-and-allocators.md)) are further instances of
  this allocator on every platform, hosted Linux included.
* **Heap errors**: Running out of memory stops the program with exit status 1
  and a message on stderr giving the request and the heap's state (size, free
  bytes, largest free block). Freeing a pointer that is not an allocated block
  (a double free, or a pointer not from the heap) stops it too.
* **Cortex-M console**: `print` and the exit status go through **semihosting**
  when a debugger handles it, otherwise to the board's **console**:
  * The MCX N947 board scripts select LPUART4 (FLEXCOMM4, P1_9 TX / P1_8 RX,
    115200 8N1), which the FRDM-MCXN947's MCU-Link presents as its virtual COM
    port (e.g. `/dev/serial/by-id/usb-NXP_Semiconductors_MCU-LINK_...-if02`).
    `\n` is sent as CR LF. A custom board script selects it with
    `__ojay_console_mcxn947 = 1;`.
  * `mps2-an505-uart.ld` selects the MPS2+ AN505's UART0 (an Arm CMSDK APB UART
    at its secure alias `0x50200000`, 115200 baud from the 20 MHz peripheral
    clock, receive interrupt IRQ 32), which QEMU's `mps2-an505` connects to its
    first `-serial`; a custom board script selects it with
    `__ojay_console_mps2 = 1;`. Everything below applies to it as to the MCX
    N947's UART. (`mps2-an505.ld` has no console: it uses semihosting, which
    QEMU provides without a debugger.)
  * A program can provide its own console by defining
    `__ojay_console_write(data: *u8, count: s64)`, for example:
    ```jai
    console :: (data: *u8, count: s64) #c_call #program_export "__ojay_console_write" { ... }
    ```
    It replaces the built-in UART.
  * Stdout and stderr share the UART, and stderr is marked: what goes to stderr
    is wrapped in the ANSI escapes `ESC[31m` ... `ESC[39m`, so a terminal shows
    it in red and `tools/run_mcxn947.py --uart` splits it back into its own
    stderr (other escapes a program prints stay in stdout). The default color is
    restored before the program exits. A custom board script that defines
    `__ojay_console_plain = 1;` sends both streams unmarked. A program's own
    console gets both streams through `__ojay_console_write`, unless it also
    defines `__ojay_console_write_error(data: *u8, count: s64)` for stderr.
    Without semihosting the program ends in a `wfi` loop at the global label
    `__ojay_exited`, with `r0 = 0xE417C0DE` and `r1` = its exit status, where a
    debugger can read them.
  * Console input (the `Console` module) comes from the UART's receiver, or from
    the program's `__ojay_console_read(data: *u8, count: s64) -> s64` when it
    defines one. The UART's receive interrupt (LP_FLEXCOMM4, IRQ 39, or the
    AN505's UART0 RX, IRQ 32; enabled when the UART is set up at startup) moves
    every byte into a 512-byte ring buffer as it arrives, so input that comes
    while the program is busy is kept (beyond 512 unread bytes the newest are
    dropped); a read sleeps (`wfi`) until there is some. A terminal's Enter (CR
    or CR LF) arrives as `\n`, and Ctrl-D ends the input (reads then return 0).
  * The runtime's vector table holds the core exceptions and the device
    interrupts up to IRQ 39 (those it does not use go to a handler that reports
    an unexpected interrupt); the reset handler points `VTOR` at it.
* **Cortex-M semihosting**: A semihosting call halts the core whenever halting
  debug is enabled (`DHCSR.C_DEBUGEN`), even when the debugger that enabled it
  has gone, and that bit survives resets until a power cycle (LinkServer leaves
  it set). So on a board with a console the runtime only uses semihosting when
  the debugger announces itself by starting the program at `Reset_Handler` with
  `r0 = 0x5E41D0B6` and `r1` = its complement (`tools/run_mcxn947.py` does).
  Other debuggers (LinkServer, J-Link, pyOCD) show the output on the console
  instead, and a program started by a reset never halts in a semihosting call.
  On a board script without a console (and on QEMU, `mps2-an505.ld`)
  semihosting is used whenever `C_DEBUGEN` is set; with no debugger output is
  dropped.
* **Faults**: Print the fault type and `CFSR`/`HFSR` (ARM) or
  `mcause`/`mepc`/`mtval` (RISC-V), then exit with status 134.
* **ESP32-C6**: Startup turns off the watchdogs (timer groups, RTC, and super
  watchdog). Semihosting goes to the debugger's stdout/stderr; when no debugger
  is attached the semihosting trap is caught and output goes to the chip's USB
  Serial/JTAG port (e.g. `/dev/ttyACM0`) instead, and console input comes from
  it too (as on the MCX N947's UART: CR becomes `\n`, Ctrl-D ends the input).
* **Generic RISC-V (`libojayrt_riscv32_ilp32f.a`, `libojayrt_riscv32_ilp32d.a`)**:
  For cores with an FPU. Startup turns the FPU on (`mstatus.FS`, `fcsr`
  cleared), sets up the trap handler (faults are reported as on the ESP32-C6),
  and thread switches save the FP registers and `fcsr`. Semihosting carries the
  console (`:tt`), the arguments, and the exit status, as under QEMU with
  `-semihosting-config enable=on`; without a debugger output goes to the
  program's `__ojay_console_write` (and stderr to `__ojay_console_write_error`)
  and input comes from its `__ojay_console_read`, if it defines them. These
  libraries have no chip-specific code (no watchdogs, no UART driver).

## Running on an ESP32-C6

`tools/run_esp32c6.py hello-esp32c6.elf` loads the image into SRAM through the
chip's built-in USB-JTAG with Espressif's OpenOCD (newest
`~/.espressif/tools/openocd-esp32`, or `$OJAY_ESP_OPENOCD`), runs it, forwards
its output, and returns its exit status. Flash is not touched. With several
boards attached, pick one with `--usb-location <bus-port>` (see `lsusb -t`).
Espressif's OpenOCD does not map the `:tt` semihosting console, so the runtime
writes to the debugger's stdout/stderr handles (1 and 2) directly.

## Running on an FRDM-MCXN947

These are development tools, separate from the compiler:

* `tools/run_mcxn947.py image.elf` runs an image through the board's MCU-Link,
  forwarding its output and returning its exit status. RAM images
  (`mcxn947-ram.ld`) are loaded with OpenOCD (`tools/mcxn947.cfg`) without
  touching flash.
* Flash images need `--flash`: they are programmed through OpenOCD, then started
  from their reset vector under it (images linked at the flash's secure alias,
  `0x10000000` up, as Zephyr links them, are programmed at the same flash).
  OpenOCD 0.12 has no MCX N flash driver, so `tools/mcxn947.cfg` calls the
  chip's ROM flash API (`mcxn947_flash_write file.bin address`: `flash_init`,
  `flash_erase` of the 8 KB sectors, `flash_program` in 64 KB chunks staged in
  SRAM, then `verify_image`), with the core halted and a `BKPT` in SRAM as the
  return address; the runner builds the binary from the ELF's load segments and
  resets the chip afterwards.
* `--linkserver` programs with NXP LinkServer instead
  (`/opt/linkserver/LinkServer`, or set `OJAY_LINKSERVER`).
* `--program-only` programs the image and resets the board, which then runs it
  on its own (output on the virtual COM port).
* `--uart` starts the program without announcing semihosting, reads its output
  from the virtual COM port (`--vcom` to choose the device), and reads its exit
  status from `r0`/`r1` — i.e., runs it as it runs without a debugger; what the
  program writes to stderr (marked on the UART; see above) goes to the runner's
  stderr. The runner's standard input is sent to the UART once the program has
  printed something, a byte a millisecond, followed by Ctrl-D. With semihosting
  the program's console input is OpenOCD's standard input.
  `tests/run_tests.py --arm=board-uart` runs the tests that way (those that need
  semihosting skip that configuration with `// SKIP: uart`).
* OpenOCD runs in a new temporary directory (or `--dir`): a program's
  semihosting file calls (the `File` module) work there.
* The core's debug port only appears after a session is opened through NXP's
  Debug Mailbox; `tools/mcxn947.cfg` does this (it resets the chip).
* A real cold boot from flash: `tools/run_mcxn947.py --program-only hello.elf`,
  or `LinkServer flash MCXN947:FRDM-MCXN947 load hello.elf`; the program then
  prints on the virtual COM port.

## Running under QEMU (MPS2+ AN505)

Images linked with `mps2-an505.ld` run under:

```sh
qemu-system-arm -M mps2-an505 -nographic \
    -semihosting-config enable=on,target=native -kernel image.elf
```

(Pass program arguments as `,arg=...` in the semihosting options.) QEMU's
semihosting carries the console, the arguments, files, and the exit status.

Images linked with `mps2-an505-uart.ld` run as on the board without a debugger:
`tools/run_mps2.py image.elf` starts QEMU with UART0 on its pipes, sends its own
standard input to the UART (then Ctrl-D), writes the program's output to stdout
and what it marked as stderr to stderr, and returns the exit status, which it
reads through QEMU's gdbstub (a breakpoint at `__ojay_exited`, then `r0`/`r1`).
`tests/run_tests.py --arm=qemu-uart` runs the tests that way. QEMU is
`qemu-system-arm` on `PATH`, in `~/.local/xpack/*/bin` (xPack QEMU Arm), or
`$OJAY_QEMU_ARM`.

## Register Definitions from SVD Files and CMSIS Headers

`tools/regs2jai.py` turns a CMSIS-SVD file or a CMSIS device header into a Jai
file to `#load`, following the CMSIS naming conventions so C code ports over
directly:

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
register fields get `_MASK` and `_SHIFT` constants and a helper procedure like
the C macro (`PORT_PCR_MUX(x)`).

* **SVD**: Registers are placed at their offsets. Gaps become `_reserved` byte
  arrays, registers sharing an address become anonymous unions, and register and
  cluster arrays become Jai arrays. Peripherals with the same layout share a
  struct. Enumerated field values become constants
  (`<TYPE>_<REG>_<FIELD>_<VALUE>`) unless `--no-enums` is given. Interrupts
  become `<NAME>_IRQn` constants.
* **Headers**: The header goes through the C preprocessor (`clang -E`, or
  `--cc`). Compiler options after `--` select the target and the `#if` branches,
  as in a C build. The tool translates struct typedefs, enums, integer
  `#define`s, peripheral pointer `#define`s, and `NAME(x)` field macros. It
  skips what has no Jai equivalent, such as bitfield structs (the CMSIS core's
  `APSR_Type` and similar), inline functions, and macros that are not constants.
  Declarations from system headers are dropped; `--include` / `--exclude` (path
  regexes) choose the files.

It prints a warning for anything it has to skip or rename, such as duplicate
names in the source.
