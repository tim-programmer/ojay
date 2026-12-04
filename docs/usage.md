# Usage and Linking

## Compiling

The compilers only compile: each run turns one Jai program (plus whatever it
`#load`s / `#import`s) into one object file. Linking is done with the platform's
normal linker against the ojay runtime library, and flashing or running the
result is left to the usual tools.

```sh
build/bin/ojay-x86_64 -O2 hello.jai          # -> hello.o
build/bin/ojay-arm32  -O2 hello.jai -o hello.arm32.o
build/bin/ojay-riscv  -O2 hello.jai -o hello.riscv.o
```

Options: `-o`, `-c` (object, the default), `-S` (assembly), `--emit-llvm`,
`-O0..-O3`, `--target`, `--cpu`, `--features`, `--abi`, `--pic`/`--no-pic`,
`-I`, `--no-bounds-check`, `--os none|freertos|zephyr` (bare-metal targets: the
RTOS the program runs under; see [Running under an RTOS](rtos.md)). See
`--help`.

If the program defines `main`, the object also defines the C entry point `main`;
otherwise it is a library object. `#system_library` dependencies are recorded in
the object's `.deplibs` section, which `ld.lld` honors; with other linkers pass
them as `-l` options.

## Errors

The compiler reports every error it finds, in order of place, up to 100, and
writes no output. The parser skips a statement that does not parse (to its `;`,
or the `}` closing a block it opened) and reads on; after syntax errors nothing
is checked. The checker goes on with the next statement, declaration, or
procedure after an error. What failed is not reported again where it is used: a
declaration that failed (a variable, constant, procedure, or a struct whose
layout failed) is dropped silently from the statements that use it, an error in
a macro or polymorphic procedure is reported once, and code with errors is never
run by `#run`.

## Linking

`build/lib/ojay/` (or `<prefix>/lib/ojay/` after `ninja install`) holds the
runtime libraries and the board linker scripts. `examples/CMakeLists.txt` shows
the complete flow for every board (see [Examples](examples.md)).

### x86-64 Linux (with libc)

```sh
cc hello.o $OJAY/lib/ojay/libojayrt_x86_64_hosted.a -lm -o hello
```

### x86-64 Linux (static, without libc)

Compile with `--no-pic`:

```sh
ld.lld -static --gc-sections hello.o $OJAY/lib/ojay/libojayrt_x86_64_freestanding.a -o hello
```

### AArch64 Linux (with libc)

Use `ojay-x86_64 --target aarch64-unknown-linux-gnu`. Any AArch64 GCC with glibc
links it, and `qemu-aarch64 -L <sysroot>` runs it on another machine:

```sh
build/bin/ojay-x86_64 --target aarch64-unknown-linux-gnu -O2 hello.jai -o hello.a64.o
aarch64-linux-gnu-gcc hello.a64.o $OJAY/lib/ojay/libojayrt_aarch64_hosted.a -lm -o hello-a64
qemu-aarch64 -L /usr/aarch64-linux-gnu ./hello-a64
```

A `--target` of another architecture uses that architecture's generic CPU unless
`--cpu` / `--features` are given. `#asm` has no AArch64 support yet.

### ARM Cortex-M33 (bare metal)

`arm-none-eabi-gcc` supplies `libgcc` (which handles 64-bit division and
`float64`) and newlib's `libm`:

```sh
arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
    -nostdlib -nostartfiles -Wl,--gc-sections \
    -L$OJAY/lib/ojay/boards -T mcxn947-flash.ld \
    hello.arm32.o $OJAY/lib/ojay/libojayrt_arm32_baremetal.a \
    -Wl,--start-group -lm -lc_nano -lgcc -Wl,--end-group -o hello.elf
```

Under FreeRTOS or Zephyr: compile with `--os freertos` / `--os zephyr` and link
the object into the RTOS application with `libojayrt_arm32_freertos.a` /
`libojayrt_arm32_zephyr.a` and the RTOS glue (see
[Running under an RTOS](rtos.md)).

### RISC-V ESP32-C6

`riscv32-esp-elf-gcc` supplies `libgcc` (which handles floating point and 64-bit
division) and newlib's `libm`:

```sh
riscv32-esp-elf-gcc -march=rv32imac_zicsr_zifencei -mabi=ilp32 \
    -nostdlib -nostartfiles -Wl,--gc-sections \
    -L$OJAY/lib/ojay/boards -T esp32c6.ld \
    hello.riscv.o $OJAY/lib/ojay/libojayrt_riscv32_esp32c6.a \
    -Wl,--start-group -lm -lc_nano -lgcc -Wl,--end-group -o hello-esp32c6.elf
```

ESP32-C6 programs run entirely from SRAM. To boot one from flash with the
ESP-IDF second-stage bootloader already on the chip, link with `esp32c6-app.ld`,
convert, and write it to the application partition:

```sh
esptool --chip esp32c6 elf2image --output hello-app.bin hello-esp32c6-app.elf
esptool --chip esp32c6 write-flash 0x10000 hello-app.bin
```

The ESP-IDF v6 bootloader requires an application descriptor (`esp_app_desc_t`)
at the start of the first segment and exactly two flash-mapped segments; the
runtime and `esp32c6-app.ld` provide both (the code itself never runs from
flash). Output then appears on the chip's USB Serial/JTAG port.

### RISC-V with FPU (`ilp32f` / `ilp32d`)

For generic RISC-V cores with an FPU (e.g. on QEMU's `virt` board), any RISC-V
GCC with matching multilibs (such as xPack's `riscv-none-elf-gcc`) supplies
`libgcc` and newlib:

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

For `ilp32d`: `--features +m,+a,+c,+f,+d --abi ilp32d`,
`-march=rv32imafdc_zicsr_zifencei -mabi=ilp32d`, and
`libojayrt_riscv32_ilp32d.a`. Mixing objects of different float ABIs is a link
error (the libraries' ELF flags say single- or double-float ABI).

## Board Linker Scripts

Board linker scripts live in `runtime/boards/` (staged to `lib/ojay/boards/`):

| Script | Layout |
|--------|--------|
| `mcxn947-flash.ld` | NXP MCX N947 core 0: code in flash at `0x0`, data in SRAM |
| `mcxn947-ram.ld` | MCX N947: everything in SRAM, for loading with a debugger |
| `mps2-an505.ld` | Arm MPS2+ AN505 (Cortex-M33), e.g. `qemu-system-arm -M mps2-an505`, console through semihosting |
| `mps2-an505-uart.ld` | Same as `mps2-an505.ld`, with the console on UART0 (QEMU: `-serial stdio`) |
| `esp32c6.ld` | ESP32-C6 HP core: code and data in SRAM (`0x40800000`–`0x40860000`), for loading with a debugger |
| `esp32c6-app.ld` | ESP32-C6: the same, plus what the ESP-IDF bootloader needs to boot it from flash |
| `qemu-virt-riscv32.ld` | QEMU `virt` (`qemu-system-riscv32 -M virt -bios none`): code and data in DRAM at `0x80000000`, for the `ilp32f` / `ilp32d` runtimes |

A custom board script defines the `CODE` and `RAM` memory regions and
`STACK_SIZE`, then does `INCLUDE cortexm-sections.ld` (ARM) or
`INCLUDE riscv-sections.ld` (RISC-V). A Cortex-M script also gives the core
clock as `__ojay_core_clock_hz = <Hz>;` (SysTick counts it for the `Thread`
module's clock; 48 MHz when omitted).
