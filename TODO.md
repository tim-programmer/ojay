# TODO

What is implemented is documented in `README.md` and `docs/`; this file lists only what is not done yet.

## Language server (`ojay-lsp`)

- [ ] Publish the VS Code extension on the Marketplace and Open VSX (it packages and is tested in an
      Extension Host; publishing needs the publisher accounts: see `editors/vscode/README.md`)

## C ABI

- [ ] Other targets' C ABIs (only scalars cross the C boundary there): Apple's AArch64 variant,
      Windows x64
- [ ] AArch64 Linux: `#asm` (its registers and syntax), a static runtime without libc
- [ ] RISC-V ilp32f / ilp32d runtimes on real hardware (verified under QEMU `virt` only), with a
      chip's UART console

## Runtime and modules

- [ ] More modules: `POSIX` for other targets (macOS); `File` on bare metal without a debugger
      (flash storage)

## Targets and boards

- [ ] RTOS support beyond the Cortex-M33 under FreeRTOS and Zephyr: RISC-V (the ESP32-C6 under
      ESP-IDF's FreeRTOS or Zephyr), other RTOSes (a glue file implementing
      `runtime/rtos/ojay_rtos.h`), the File module under an RTOS (no semihosting there)
- [ ] More RISC-V chips beyond the ESP32-C6
