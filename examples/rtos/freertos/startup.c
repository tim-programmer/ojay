/*
 * Startup for the FRDM-MCXN947 (Cortex-M33 core 0) under FreeRTOS: the
 * vector table and the reset handler. With an RTOS the ojay runtime
 * (libojayrt_arm32_freertos.a) has no startup code of its own: this is the
 * application's, as it would be without Jai (NXP's SDK has the same, for
 * every interrupt).
 *
 *   SVCall, PendSV, SysTick   FreeRTOS's port (ARM_CM33_NTZ)
 *   IRQ 39 (LP_FLEXCOMM4)     the ojay runtime's console UART: input
 *   faults                    reported through Jai (jai_panic), then stop
 */
#include <stdint.h>

/* The linker script's (cortexm-sections.ld). */
extern uint8_t __stack_top[], __heap_end[];
extern uint8_t __data_load[], __data_start[], __data_end[], __bss_start[], __bss_end[];

int main(int argc, char **argv);  /* Jai's main (app.jai) */
void jai_panic(const char *what, int32_t detail);

void SVC_Handler(void);      /* FreeRTOS */
void PendSV_Handler(void);
void SysTick_Handler(void);
void __ojay_mcx_uart_irq(void);  /* the ojay runtime: console input */

#define SCB_CPACR (*(volatile uint32_t *)0xE000ED88u)
#define SCB_VTOR (*(volatile uint32_t *)0xE000ED08u)
#define SCB_CFSR (*(volatile uint32_t *)0xE000ED28u)
#define SCB_CCR (*(volatile uint32_t *)0xE000ED14u)

typedef void (*Vector)(void);

__attribute__((noreturn, used)) static void reset(void);

/* The SRAM's ECC is on after reset (SYSCON ECC_ENABLE_CTRL); with it, part of
 * the RAM holds the ECC bits of the rest. Turn it off before the stack is
 * used, as NXP's startup code does. */
__attribute__((naked, noreturn)) void Reset_Handler(void) {
  __asm volatile(
      "ldr r0, =0x40000E44\n"
      "movs r1, #0\n"
      "str r1, [r0]\n"
      "dsb\n"
      "isb\n"
      "b reset\n");
}

static void reset(void) {
  SCB_CPACR |= 0xFu << 20;  /* the FPU (CP10, CP11) */
  __asm volatile("dsb\n isb" ::: "memory");
  SCB_CCR |= 1u << 10;      /* the fault handlers ignore stack limits (STKOFHFNMIGN) */
  __asm volatile("msr msplim, %0" ::"r"(__heap_end));  /* the main stack's bottom */
  extern const Vector vectors[];
  SCB_VTOR = (uint32_t)(uintptr_t)vectors;
  for (uint8_t *d = __data_start, *s = __data_load; d < __data_end;) *d++ = *s++;
  for (uint8_t *d = __bss_start; d < __bss_end;) *d++ = 0;
  main(0, 0);
  for (;;) {}
}

static void fault(const char *what) { jai_panic(what, (int32_t)SCB_CFSR); }
static void NMI_Handler(void) { fault("NMI (CFSR)"); }
static void HardFault_Handler(void) { fault("HardFault (CFSR)"); }
static void MemManage_Handler(void) { fault("MemManage fault (CFSR)"); }
static void BusFault_Handler(void) { fault("BusFault (CFSR)"); }
static void UsageFault_Handler(void) { fault("UsageFault (CFSR)"); }
static void SecureFault_Handler(void) { fault("SecureFault (CFSR)"); }
static void Default_Handler(void) { fault("unexpected interrupt (CFSR)"); }

#define IRQS 40
__attribute__((section(".vectors"), used)) const Vector vectors[16 + IRQS] = {
    (Vector)(uintptr_t)__stack_top,
    Reset_Handler,
    NMI_Handler,
    HardFault_Handler,
    MemManage_Handler,
    BusFault_Handler,
    UsageFault_Handler,
    SecureFault_Handler,
    0, 0, 0,
    SVC_Handler,
    Default_Handler, /* DebugMonitor */
    0,
    PendSV_Handler,
    SysTick_Handler,
    [16 ... 16 + 38] = Default_Handler,
    [16 + 39] = __ojay_mcx_uart_irq,
};
