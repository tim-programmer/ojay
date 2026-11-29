/* Arm MPS2+ FPGA with the AN505 image (Cortex-M33), or
 * `qemu-system-arm -M mps2-an505`, with the console on UART0 (QEMU: the
 * first -serial, e.g. `-serial stdio`) instead of semihosting. As
 * mps2-an505.ld otherwise: code in SSRAM1 (secure alias), data in SSRAM2. */
MEMORY
{
  CODE (rwx) : ORIGIN = 0x10000000, LENGTH = 4M
  RAM  (rwx) : ORIGIN = 0x38000000, LENGTH = 2M
}
STACK_SIZE = 64K;
__ojay_core_clock_hz = 20000000;  /* the AN505 SYSCLK (QEMU: SysTick, the clock) */
__ojay_console_mps2 = 1;
INCLUDE cortexm-sections.ld
