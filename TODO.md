# TODO

What is implemented is documented in `README.md`; this file lists only what is not done yet.

## Language server (`ojay-lsp`)

- [ ] Hover, definitions, completion and references inside templates of polymorphic procedures
      and macros that nothing instantiates (they are only known through their instances)
- [ ] Signatures of the compiler's built-in procedures (`print`, `size_of`, ...) for signature help
- [ ] Expansions of macros as checked (their body with the arguments in place) and of `#insert`
      of Code values (a printer for syntax trees); now: a macro's body, and inserted strings
- [ ] The VS Code extension on the Marketplace / Open VSX; tests of it in an Extension Host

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
- [ ] A context for `#c_call` procedures that C calls before any Jai code ran (Jai's
      `#Context`: a default-initialized `Context` that works, with its own temporary storage)
- [ ] More RISC-V chips beyond the ESP32-C6
