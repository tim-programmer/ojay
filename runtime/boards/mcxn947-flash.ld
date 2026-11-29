/* NXP MCX N947, core 0 (Cortex-M33): image in internal flash.
 * Flash is 2 MB at 0x00000000; the runtime uses the first 256 KB of the
 * contiguous system SRAM at 0x20000000. */
MEMORY
{
  CODE (rx)  : ORIGIN = 0x00000000, LENGTH = 2M
  RAM  (rwx) : ORIGIN = 0x20000000, LENGTH = 256K
}
STACK_SIZE = 32K;
/* Console without a debugger: LPUART4, the MCU-Link virtual COM port (115200 8N1). */
__ojay_console_mcxn947 = 1;
/* Board setup in the runtime's reset code (the SRAM's ECC off). */
__ojay_board_mcxn947 = 1;
__ojay_core_clock_hz = 48000000;  /* the core clock after reset (FRO_HF): SysTick, the clock */
INCLUDE cortexm-sections.ld
