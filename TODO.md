# TODO

What is implemented is documented in `README.md`; this file lists only what is not done yet.

## Language

- [ ] Compiler integration: `#run,host` (checking the code it runs a second time, with the host's
      `CPU` / `OS` and pointer size); intercepting several workspaces at once; node types for the
      syntax that is still `.OTHER` (declarations of several names, parallel assignments, `..`
      arguments, `remove`, `#asm`, backtick names, special struct members)
- [ ] Threads: preemptive scheduling on bare metal (an RTOS; the scheduler is cooperative), wait
      timeouts measured against a clock there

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

- [ ] Running under an RTOS (FreeRTOS, Zephyr), verified on the MCX N947:
      * a runtime library build without the startup code (vector table, `Reset_Handler`,
        `memcpy` / `memset`) whose heap is the RTOS's (`pvPortMalloc` / `k_malloc`: locked)
      * the context pointer per task: thread-local on Zephyr (`CONFIG_THREAD_LOCAL_STORAGE`,
        `__aeabi_read_tp`), switched in the task-switch hooks on FreeRTOS
      * a compiler option or `OS` value (`.FREERTOS`, `.ZEPHYR`) for the above
      * the Thread module over RTOS tasks, mutexes and semaphores (wait timeouts from the RTOS clock)
      * an example project for each
- [ ] More RISC-V chips beyond the ESP32-C6
