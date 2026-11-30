/* The FRDM-MCXN947 under FreeRTOS: image in flash, data in the first 256 KB
 * of SRAM. The ojay board scripts' section layout (cortexm-sections.ld, in
 * <ojay>/lib/ojay/boards) puts startup.c's vector table (.vectors) first. */
MEMORY
{
  CODE (rx)  : ORIGIN = 0x00000000, LENGTH = 2M
  RAM  (rwx) : ORIGIN = 0x20000000, LENGTH = 256K
}
/* The main stack: main until the scheduler starts, then the interrupt
 * handlers (each task has a stack of its own, from the FreeRTOS heap). */
STACK_SIZE = 4K;
/* The ojay runtime's console: LPUART4, the MCU-Link's virtual COM port
 * (115200 8N1). Without it the runtime uses semihosting when a debugger is
 * attached, or the program's own __ojay_console_write. */
__ojay_console_mcxn947 = 1;
INCLUDE cortexm-sections.ld
