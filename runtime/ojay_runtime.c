/*
 * ojay runtime support library.
 *
 * Compiled once per platform (see the platform layer below):
 *   linux hosted        - uses the C library (write, malloc, exit)
 *   linux freestanding  - talks to the Linux kernel directly, provides _start
 *   cortex-m            - bare metal: vector table, reset handler, a heap
 *                         (see "Heap" below) in the RAM the linker script
 *                         leaves free, console I/O via semihosting or the
 *                         board's UART (see "Console" below)
 *   esp32-c6            - bare metal RISC-V: watchdogs off, trap handler,
 *                         console via semihosting or the USB Serial/JTAG port
 *   riscv generic       - bare metal RISC-V with an FPU (ilp32f / ilp32d):
 *                         FPU on, trap handler, console via semihosting or
 *                         the program's __ojay_console_write
 *   cortex-m + RTOS     - OJAY_RTOS_FREERTOS / OJAY_RTOS_ZEPHYR: the cortex-m
 *                         runtime without the startup code (vector table,
 *                         reset and fault handlers, PendSV / SysTick, memcpy
 *                         and friends: the RTOS and its C library have them),
 *                         its heap, lock and clock the RTOS's, through the
 *                         glue in runtime/rtos/ (see "RTOS glue" below)
 *
 * This file must not include any libc headers; only compiler-provided
 * freestanding headers are used so it can be cross-compiled without a sysroot.
 */
#include <stddef.h>
#include <stdint.h>

/* The RISC-V bare-metal platforms share most of their code. */
#if defined(OJAY_PLATFORM_ESP32C6) || defined(OJAY_PLATFORM_RISCV_GENERIC)
#define OJAY_RISCV_BAREMETAL 1
#endif

/* Cortex-M under an RTOS (libojayrt_arm32_freertos.a, libojayrt_arm32_zephyr.a). */
#if defined(OJAY_RTOS_FREERTOS) || defined(OJAY_RTOS_ZEPHYR)
#define OJAY_RTOS 1
#if !defined(OJAY_PLATFORM_CORTEXM)
#error "the RTOS runtimes are Cortex-M runtimes"
#endif
#endif

/* The platforms whose default heap is the runtime's own allocator (see
 * "Heap"); hosted Linux uses malloc, an RTOS its own heap. */
#if !defined(OJAY_PLATFORM_LINUX_HOSTED) && !defined(OJAY_RTOS)
#define OJAY_OWN_HEAP 1
#endif

/* ------------------------------------------------------------------------ */
/* Layouts shared with the compiler (src/codegen.cpp).                       */

typedef struct {
  int64_t count;
  uint8_t *data;
} OString;

/* Allocator_Proc and Allocator (src/preload.jai). Jai procedures use the C
 * calling convention for these argument types, so C can call them. */
typedef void *(*OAllocatorProc)(int64_t mode, int64_t size, int64_t old_size, void *old_memory, void *data);
typedef struct {
  OAllocatorProc proc;
  void *data;
} OAllocator;
enum { MODE_ALLOCATE = 0, MODE_RESIZE = 1, MODE_FREE = 2 };

/* __allocate (preload.jai): an allocation through `allocator`, or through
 * context.allocator when it (or its proc) is null. The compiler passes it to
 * the runtime functions that allocate when the program uses the context;
 * otherwise they get null and use the runtime's heap. */
typedef void *(*OAllocateFn)(int64_t mode, int64_t size, int64_t old_size, void *old_memory,
                             const OAllocator *allocator);

typedef struct {
  int64_t count;
  uint8_t *data;
  int64_t allocated;
  OAllocator allocator; /* set when the array first grows (to context.allocator) */
} ODynArray;

/* Runtime type information: the layout of Type_Info and the Type_Info_*
   structs in src/core.jai (the compiler emits them; keep in sync). */
enum {
  TI_INTEGER = 0, TI_FLOAT = 1, TI_BOOL = 2, TI_STRING = 3, TI_POINTER = 4, TI_PROCEDURE = 5, TI_VOID = 6,
  TI_STRUCT = 7, TI_ARRAY = 8, TI_OVERLOAD_SET = 9, TI_ANY = 10, TI_ENUM = 11, TI_POLYMORPHIC_VARIABLE = 12,
  TI_TYPE = 13, TI_CODE = 14, TI_VARIANT = 15,
};

typedef struct OTypeInfo {
  uint32_t type; /* TI_* */
  int64_t runtime_size;
} OTypeInfo;

typedef struct {
  OTypeInfo info;
  uint8_t is_signed;
} OTypeInfoInteger;

typedef struct {
  OTypeInfo info;
  const OTypeInfo *pointer_to;
} OTypeInfoPointer;

enum { TI_ARRAY_FIXED = 0, TI_ARRAY_VIEW = 1, TI_ARRAY_RESIZABLE = 2 };

typedef struct {
  OTypeInfo info;
  const OTypeInfo *element_type;
  uint32_t array_type;
  int64_t array_count;
} OTypeInfoArray;

typedef struct {
  OString name;
  const OTypeInfo *type;
  int64_t offset_in_bytes;
  uint32_t flags;
  struct {
    int64_t count;
    const OString *data;
  } notes;
} OTypeInfoMember;

enum { TI_STRUCT_UNION = 0x2 };
enum { TI_MEMBER_CONSTANT = 0x1 };

/* Type_Info_Variant: a distinct type. */
typedef struct {
  OTypeInfo info;
  OString name;
  const OTypeInfo *variant_of;
} OTypeInfoVariant;

typedef struct {
  OTypeInfo info;
  OString name;
  struct {
    int64_t count;
    const OTypeInfoMember *data;
  } members;
  uint32_t textual_flags;
} OTypeInfoStruct;

enum { TI_ENUM_FLAGS = 0x1 };

typedef struct {
  OTypeInfo info;
  OString name;
  const OTypeInfoInteger *internal_type;
  uint32_t enum_type_flags;
  struct {
    int64_t count;
    const OString *data;
  } names;
  struct {
    int64_t count;
    const int64_t *data;
  } values;
} OTypeInfoEnum;

enum { TI_PROC_C_CALL = 0x1, TI_PROC_VARARGS = 0x2 };

typedef struct {
  int64_t count;
  const OTypeInfo *const *data;
} OTypeInfoList;

typedef struct {
  OTypeInfo info;
  OTypeInfoList argument_types;
  OTypeInfoList return_types;
  uint32_t procedure_flags;
} OTypeInfoProcedure;

typedef struct {
  OTypeInfo info;
  OTypeInfoList entries; /* the procedures' Type_Info_Procedure */
} OTypeInfoOverloadSet;

typedef struct {
  OTypeInfo info;
  OString name;
} OTypeInfoPolyVar;

typedef struct {
  const OTypeInfo *type;
  const void *value;
} OAny;

/* ------------------------------------------------------------------------ */
/* Platform layer                                                            */
/*                                                                           */
/*   OJAY_PLATFORM_LINUX_HOSTED        libc (write, malloc, exit)            */
/*   OJAY_PLATFORM_LINUX_FREESTANDING  raw Linux syscalls, own _start        */
/*   OJAY_PLATFORM_CORTEXM             bare metal: vector table, semihosting */
/*   OJAY_PLATFORM_ESP32C6             bare metal RISC-V: semihosting or     */
/*                                     USB Serial/JTAG console               */
/*   OJAY_PLATFORM_RISCV_GENERIC       bare metal RISC-V (e.g. with an FPU): */
/*                                     semihosting or the program's console  */

#if defined(OJAY_PLATFORM_LINUX_FREESTANDING)

#if !defined(__x86_64__)
#error "freestanding Linux runtime is only implemented for x86_64"
#endif
#define SYS_READ 0
#define SYS_WRITE 1
#define SYS_MMAP 9
#define SYS_MUNMAP 11
#define SYS_EXIT_GROUP 231
static long sys3(long n, long a, long b, long c) {
  long r;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
  return r;
}
static long sys6(long n, long a, long b, long c, long d, long e, long f) {
  long r;
  register long r10 __asm__("r10") = d;
  register long r8 __asm__("r8") = e;
  register long r9 __asm__("r9") = f;
  __asm__ volatile("syscall"
                   : "=a"(r)
                   : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return r;
}

static void plat_write(int fd, const void *buf, int64_t n) {
  const uint8_t *p = (const uint8_t *)buf;
  while (n > 0) {
    long r = sys3(SYS_WRITE, fd, (long)p, (long)n);
    if (r <= 0) return;
    p += r;
    n -= r;
  }
}

__attribute__((noreturn)) static void plat_exit(int code) {
  for (;;) sys3(SYS_EXIT_GROUP, code, 0, 0);
}

static int64_t plat_read(uint8_t *buf, int64_t n) {
  long r;
  do r = sys3(SYS_READ, 0, (long)buf, (long)n); while (r == -4 /* EINTR */);
  return r < 0 ? -1 : r;
}

/* More memory for the heap: at least `min` bytes at [*start, *end). */
static int plat_more_heap(size_t min, uint8_t **start, uint8_t **end) {
  size_t size = min > (1u << 20) ? (min + 4095) & ~(size_t)4095 : (1u << 20);
  long r = sys6(SYS_MMAP, 0, (long)size, 3 /*RW*/, 0x22 /*PRIVATE|ANON*/, -1, 0);
  if (r < 0 && r > -4096) return 0;
  *start = (uint8_t *)r;
  *end = (uint8_t *)r + size;
  return 1;
}

#elif defined(OJAY_PLATFORM_CORTEXM)

#if defined(OJAY_RTOS)
/* RTOS glue: runtime/rtos/freertos/ojay_freertos.c or
 * runtime/rtos/zephyr/ojay_zephyr.c, compiled in the application's build with
 * the RTOS's headers (so this library needs none of them). The Thread module
 * calls the glue's task, mutex and semaphore functions directly. */
#include "rtos/ojay_rtos.h"
#else
/* Symbols provided by the board linker script. */
extern uint8_t __heap_start[], __heap_end[];
#endif
/* Defined (to any address) by linker scripts for simulators such as QEMU,
 * where semihosting works without a debugger attached. */
extern uint8_t __ojay_semihost_always __attribute__((weak));

#define SCB_DHCSR (*(volatile uint32_t *)0xE000EDF0u)

/* Console.
 *
 * Output goes to semihosting when a debugger handles it, otherwise to the
 * board's console: a program-provided `__ojay_console_write` (for example a
 * Jai `#c_call #program_export "__ojay_console_write"` procedure; stderr goes
 * to `__ojay_console_write_error` when the program defines that too), else
 * the built-in UART driver the board script selects (`__ojay_console_mcxn947`:
 * LPUART4 on the FRDM-MCXN947, the MCU-Link's virtual COM port).
 *
 * The UART carries both streams: what goes to stderr is wrapped in the ANSI
 * escapes ESC[31m ... ESC[39m (red, then the default color), so a terminal
 * shows it in red and tools/run_mcxn947.py --uart splits the streams apart
 * again. A board script that defines `__ojay_console_plain` turns the
 * escapes off. Input is interrupt-driven: the UART's receive interrupt moves
 * each byte into a ring buffer (MCX_RX_RING bytes) as it arrives, so input
 * is kept while the program does something else, and reads take it from
 * there.
 *
 * A semihosting call (bkpt 0xAB) halts the core whenever halting debug is
 * enabled (DHCSR.C_DEBUGEN), whether or not a debugger is still there to
 * resume it, and that bit survives resets until a power cycle. So on boards
 * with a console, semihosting is only used when the debugger announced
 * itself: it starts the program at Reset_Handler with r0 = OJAY_DEBUGGER_MAGIC
 * and r1 = ~OJAY_DEBUGGER_MAGIC (tools/run_mcxn947.py does). Boards without a
 * console keep using semihosting whenever C_DEBUGEN is set, as nothing else
 * could show the output. */
#define OJAY_DEBUGGER_MAGIC 0x5E41D0B6u
extern uint8_t __ojay_console_mcxn947 __attribute__((weak));
extern uint8_t __ojay_console_mps2 __attribute__((weak));
extern uint8_t __ojay_console_plain __attribute__((weak));
extern void __ojay_console_write(const uint8_t *data, int64_t len) __attribute__((weak));
extern void __ojay_console_write_error(const uint8_t *data, int64_t len) __attribute__((weak));

static int debugger_announced; /* set by Reset_Handler */

static int have_console(void) {
  return __ojay_console_write != 0 || (uintptr_t)&__ojay_console_mcxn947 != 0 ||
         (uintptr_t)&__ojay_console_mps2 != 0;
}

static int semihost_available(void) {
#if defined(OJAY_RTOS_ZEPHYR)
  return 0;  /* (Zephyr's console is its UART) */
#endif
  if ((uintptr_t)&__ojay_semihost_always != 0) return 1;
  if ((SCB_DHCSR & 1u) == 0) return 0; /* C_DEBUGEN clear: bkpt would fault */
  return debugger_announced || !have_console();
}

/* ---- FRDM-MCXN947: LP_FLEXCOMM4 as LPUART, TX on P1_9, RX on P1_8 (ALT2),
 * clocked from FRO 12 MHz, 115200 8N1. Register layout from NXP's
 * MCXN947 device headers (SYSCON, SCG, PORT, LP_FLEXCOMM, LPUART). */
#define MMIO(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define MCX_SYSCON 0x40000000u
#define MCX_SCG0 0x40044000u
#define MCX_PORT1 0x40117000u
#define MCX_FC4 0x400B4000u
#define LPUART_BAUD 0x10u
#define LPUART_STAT 0x14u
#define LPUART_CTRL 0x18u
#define LPUART_DATA 0x1Cu
#define LPUART_FIFO 0x28u
#define LPUART_STAT_TDRE (1u << 23)
#define LPUART_STAT_TC (1u << 22)
#define LPUART_STAT_RDRF (1u << 21)
#define LPUART_STAT_ERRORS (0xFu << 16) /* OR, NF, FE, PF (write 1 to clear) */

#define NVIC_ISER(n) MMIO(0xE000E100u + 4u * (n))

/* Which built-in UART the board script selected. Under Zephyr it is
 * Zephyr's console UART (through the glue), whatever the board. */
#if defined(OJAY_RTOS_ZEPHYR)
static int uart_is_rtos(void) { return 1; }
#else
static int uart_is_rtos(void) { return 0; }
#endif
static int uart_is_mcx(void) { return !uart_is_rtos() && (uintptr_t)&__ojay_console_mcxn947 != 0; }
static int uart_is_mps2(void) { return !uart_is_rtos() && (uintptr_t)&__ojay_console_mps2 != 0; }
static int have_uart(void) { return uart_is_rtos() || uart_is_mcx() || uart_is_mps2(); }

static int uart_ready;

/* Received bytes, from the receive interrupt (head) to uart_read (tail).
 * The indices only grow; a byte that finds the ring full is dropped. */
#define UART_RX_RING 512
static volatile uint8_t uart_rx_ring[UART_RX_RING];
static volatile uint32_t uart_rx_head, uart_rx_tail;

static void uart_received(uint8_t c) {
  uint32_t h = uart_rx_head;
  if (h - uart_rx_tail < UART_RX_RING) {
    uart_rx_ring[h % UART_RX_RING] = c;
    uart_rx_head = h + 1;
  }
}

#define LPUART_CTRL_RIE (1u << 21)
#define MCX_LP_FLEXCOMM4_IRQ 39

/* LP_FLEXCOMM4's interrupt (vector 16 + MCX_LP_FLEXCOMM4_IRQ): moves what
 * the receive FIFO holds into the ring and clears receive errors (overrun). */
void __ojay_mcx_uart_irq(void) {
  for (;;) {
    uint32_t stat = MMIO(MCX_FC4 + LPUART_STAT);
    if (stat & LPUART_STAT_ERRORS) MMIO(MCX_FC4 + LPUART_STAT) = stat & LPUART_STAT_ERRORS;
    if (!(stat & LPUART_STAT_RDRF)) break;
    uart_received((uint8_t)MMIO(MCX_FC4 + LPUART_DATA));
  }
}

static void mcx_uart_init(void) {
  MMIO(MCX_SCG0 + 0x200) |= 1u << 5;          /* SIRCCSR.SIRC_CLK_PERIPH_EN: FRO 12 MHz to peripherals */
  MMIO(MCX_SYSCON + 0x220) = 1u << 14;        /* AHBCLKCTRLSET0: PORT1 */
  MMIO(MCX_SYSCON + 0x224) = 1u << 15;        /* AHBCLKCTRLSET1: LP_FLEXCOMM4 */
  MMIO(MCX_SYSCON + 0x140) = 1u << 14;        /* PRESETCTRLCLR0: PORT1 out of reset */
  MMIO(MCX_SYSCON + 0x144) = 1u << 15;        /* PRESETCTRLCLR1: LP_FLEXCOMM4 out of reset */
  MMIO(MCX_SYSCON + 0x2B0 + 4 * 4) = 2;       /* FCCLKSEL4: FRO 12 MHz */
  MMIO(MCX_SYSCON + 0x850 + 4 * 4) = 1u << 30; /* FLEXCOMM4CLKDIV: halt, then divide by 1 */
  MMIO(MCX_SYSCON + 0x850 + 4 * 4) = 0;
  for (int i = 0; i < 100000 && (MMIO(MCX_SYSCON + 0x850 + 4 * 4) & (1u << 31)); i++) {}
  MMIO(MCX_FC4 + 0xFF8) = (MMIO(MCX_FC4 + 0xFF8) & ~7u) | 1u; /* PSELID: LPUART */
  MMIO(MCX_FC4 + LPUART_CTRL) = 0;
  /* 12 MHz / (26 * 4) = 115385 baud (+0.16%): OSR = 26 - 1, SBR = 4. */
  MMIO(MCX_FC4 + LPUART_BAUD) = (25u << 24) | 4u;
  MMIO(MCX_FC4 + LPUART_FIFO) |= (1u << 7) | (1u << 3); /* TXFE, RXFE: the FIFOs */
  MMIO(MCX_FC4 + LPUART_CTRL) = (1u << 19) | (1u << 18); /* TE (the transmitter idles high), RE */
  /* Route the pins only now, with a pull-up on TX, so the line never goes
   * low (which the receiver would take for a NUL byte or a break). */
  MMIO(MCX_PORT1 + 0x80 + 4 * 9) = (2u << 8) | 3u;          /* PCR9: TX, ALT2, pull-up */
  MMIO(MCX_PORT1 + 0x80 + 4 * 8) = (2u << 8) | (1u << 12) | 3u; /* PCR8: RX, ALT2, input buffer, pull-up */
  /* Receive interrupt: when the FIFO holds more than WATER.RXWATER (0) bytes. */
  MMIO(MCX_FC4 + LPUART_CTRL) |= LPUART_CTRL_RIE;
  NVIC_ISER(MCX_LP_FLEXCOMM4_IRQ / 32) = 1u << (MCX_LP_FLEXCOMM4_IRQ % 32);
}

/* ---- Arm MPS2+ AN505 (and QEMU's mps2-an505): UART0, an Arm CMSDK APB UART
 * (registers from the CMSDK technical reference manual), at its secure
 * alias, 115200 baud from the 20 MHz peripheral clock; its receive
 * interrupt is IRQ 32 (the AN505 application note's interrupt map). */
#define MPS2_UART0 0x50200000u
#define CMSDK_DATA 0x00u
#define CMSDK_STATE 0x04u   /* TXBF (bit 0), RXBF (bit 1), TX / RX overrun (bits 2, 3; write 1 to clear) */
#define CMSDK_CTRL 0x08u    /* TXEN, RXEN, TXINTEN, RXINTEN, ... */
#define CMSDK_INTCLEAR 0x0Cu
#define CMSDK_BAUDDIV 0x10u
#define MPS2_UART0_RX_IRQ 32

void __ojay_mps2_uart_irq(void) {
  MMIO(MPS2_UART0 + CMSDK_INTCLEAR) = 2u;  /* RX */
  while (MMIO(MPS2_UART0 + CMSDK_STATE) & 2u) uart_received((uint8_t)MMIO(MPS2_UART0 + CMSDK_DATA));
  MMIO(MPS2_UART0 + CMSDK_STATE) = 0xCu;   /* overruns */
}

static void mps2_uart_init(void) {
  MMIO(MPS2_UART0 + CMSDK_BAUDDIV) = 20000000u / 115200u;
  MMIO(MPS2_UART0 + CMSDK_CTRL) = 1u | 2u | 8u;  /* TXEN, RXEN, RXINTEN */
  /* Reading DATA drops a stale byte, and makes QEMU's UART (which only
   * checks for input again when DATA is read) start taking input. */
  (void)MMIO(MPS2_UART0 + CMSDK_DATA);
  NVIC_ISER(MPS2_UART0_RX_IRQ / 32) = 1u << (MPS2_UART0_RX_IRQ % 32);
}

static void uart_init(void) {
  if (uart_is_rtos()) {}  /* (Zephyr set it up) */
  else if (uart_is_mcx()) mcx_uart_init();
  else mps2_uart_init();
  uart_ready = 1;
}

/* Which stream the UART is carrying (2: inside the stderr escapes). */
static int uart_stream = 1;

static void uart_put(uint8_t c) {
#if defined(OJAY_RTOS_ZEPHYR)
  __ojay_rtos_console_putc(c);
  return;
#endif
  if (uart_is_mcx()) {
    while (!(MMIO(MCX_FC4 + LPUART_STAT) & LPUART_STAT_TDRE)) {}
    MMIO(MCX_FC4 + LPUART_DATA) = c;
  } else {
    while (MMIO(MPS2_UART0 + CMSDK_STATE) & 1u) {}
    MMIO(MPS2_UART0 + CMSDK_DATA) = c;
  }
}

static void uart_switch(int fd) {
  int stream = fd == 2 ? 2 : 1;
  if (stream == uart_stream || (uintptr_t)&__ojay_console_plain != 0) return;
  const char *esc = stream == 2 ? "\033[31m" : "\033[39m";
  while (*esc) uart_put((uint8_t)*esc++);
  uart_stream = stream;
}

static void uart_write(int fd, const uint8_t *p, int64_t n) {
  if (!uart_ready) uart_init();
  uart_switch(fd);
  for (int64_t i = 0; i < n; i++) {
    if (p[i] == '\n') uart_put('\r');
    uart_put(p[i]);
  }
}

/* Waits for at least one byte, then takes what has arrived (up to n) from
 * the ring. A terminal's Enter (CR, or CR LF) becomes "\n", and Ctrl-D ends
 * the input (reads then return 0). */
static int64_t uart_read(uint8_t *p, int64_t n) {
  static int after_cr;
  static int ended;
  if (ended) return 0;
  if (!uart_ready) uart_init();
  int64_t got = 0;
  while (got < n) {
#if defined(OJAY_RTOS_ZEPHYR)
    for (int c; uart_rx_head - uart_rx_tail < UART_RX_RING && (c = __ojay_rtos_console_getc()) >= 0;)
      uart_received((uint8_t)c);
#endif
    if (uart_rx_tail == uart_rx_head) {
      if (got > 0) break;
#if defined(OJAY_RTOS)
      __ojay_rtos_sleep_ms(1);  /* (the other tasks run meanwhile) */
#else
      /* Sleep until the next interrupt; with interrupts masked between the
       * check and the wfi, a byte arriving in between still wakes it. */
      __asm__ volatile("cpsid i" ::: "memory");
      if (uart_rx_tail == uart_rx_head) __asm__ volatile("wfi");
      __asm__ volatile("cpsie i" ::: "memory");
#endif
      continue;
    }
    uint32_t t = uart_rx_tail;
    uint8_t c = uart_rx_ring[t % UART_RX_RING];
    uart_rx_tail = t + 1;
    if (c == 4) {  /* Ctrl-D: the end of the input (this read's bytes come first) */
      ended = 1;
      break;
    }
    if (c == '\n' && after_cr) {
      after_cr = 0;
      continue;
    }
    after_cr = c == '\r';
    p[got++] = after_cr ? '\n' : c;
  }
  return got;
}

static void console_write(int fd, const void *buf, int64_t n) {
  if (fd == 2 && __ojay_console_write_error) __ojay_console_write_error((const uint8_t *)buf, n);
  else if (__ojay_console_write) __ojay_console_write((const uint8_t *)buf, n);
  else if (have_uart()) uart_write(fd, (const uint8_t *)buf, n);
}

extern int64_t __ojay_console_read(uint8_t *data, int64_t len) __attribute__((weak));

static int64_t console_read(uint8_t *buf, int64_t n) {
  if (__ojay_console_read) return __ojay_console_read(buf, n);
  if (have_uart()) return uart_read(buf, n);
  return -1;
}

static void console_drain(void) {
  if (!__ojay_console_write && uart_ready && !uart_is_rtos()) {
    uart_switch(1);  /* (the terminal's color back to the default) */
    if (uart_is_mcx()) while (!(MMIO(MCX_FC4 + LPUART_STAT) & LPUART_STAT_TC)) {}
    else while (MMIO(MPS2_UART0 + CMSDK_STATE) & 1u) {}
  }
}

static int semihost(int op, void *arg) {
  register int r0 __asm__("r0") = op;
  register void *r1 __asm__("r1") = arg;
  __asm__ volatile("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
  return r0;
}

enum { SH_OPEN = 0x01, SH_WRITE = 0x05, SH_READ = 0x06, SH_GET_CMDLINE = 0x15, SH_EXIT = 0x18,
       SH_EXIT_EXTENDED = 0x20 };

static int sh_handles[3] = {-1, -1, -1};

static int sh_handle(int fd) {
  if (fd < 0 || fd > 2) fd = 1;
  if (sh_handles[fd] < 0) {
    /* ":tt" is the console; mode 0 = "r" (stdin), 4 = "w" (stdout), 8 = "a" (stderr). */
    static const char tt[] = ":tt";
    uintptr_t args[3] = {(uintptr_t)tt, fd == 0 ? 0u : fd == 1 ? 4u : 8u, 3};
    sh_handles[fd] = semihost(SH_OPEN, args);
  }
  return sh_handles[fd];
}

static void plat_write(int fd, const void *buf, int64_t n) {
  if (n <= 0) return;
  if (!semihost_available()) {
    console_write(fd, buf, n);
    return;
  }
  uintptr_t args[3] = {(uintptr_t)sh_handle(fd), (uintptr_t)buf, (uintptr_t)n};
  semihost(SH_WRITE, args);
}

static int64_t plat_read(uint8_t *buf, int64_t n) {
  if (!semihost_available()) return console_read(buf, n);
  uintptr_t args[3] = {(uintptr_t)sh_handle(0), (uintptr_t)buf, (uintptr_t)n};
  int r = semihost(SH_READ, args);  /* the bytes not read */
  return r < 0 || r > n ? -1 : n - r;
}

/* Without semihosting the program ends in a wfi loop, at the global label
 * __ojay_exited, with r0 = OJAY_EXITED_MAGIC and r1 = the exit status, where
 * a debugger can read them (tools/run_mps2.py breaks there). */
#define OJAY_EXITED_MAGIC 0xE417C0DEu

__asm__(".section .text.__ojay_exited, \"ax\", %progbits\n"
        ".global __ojay_exited\n"
        ".type __ojay_exited, %function\n"
        ".thumb_func\n"
        "__ojay_exited:\n"
        "  wfi\n"
        "  b __ojay_exited\n");
__attribute__((noreturn)) void __ojay_exited(uint32_t magic, uint32_t status);

__attribute__((noreturn)) static void plat_exit(int code) {
#if defined(OJAY_RTOS)
  /* The whole program stops: no task runs again (no interrupt either; the
   * UART is polled). */
  __asm__ volatile("cpsid i" ::: "memory");
#endif
  if (!semihost_available()) {
    console_drain();
    __ojay_exited(OJAY_EXITED_MAGIC, (uint32_t)code);
  }
  {
    /* ADP_Stopped_ApplicationExit with an exit code (SYS_EXIT_EXTENDED),
     * falling back to plain SYS_EXIT for hosts that lack it. */
    uintptr_t args[2] = {0x20026, (uintptr_t)code};
    semihost(SH_EXIT_EXTENDED, args);
    semihost(SH_EXIT, (void *)(uintptr_t)(code == 0 ? 0x20026 : 0x20023 /* RunTimeErrorUnknown */));
  }
  for (;;) __asm__ volatile("wfi");
}

#if !defined(OJAY_RTOS)
/* The heap is the RAM between .bss and the stack, given out once. */
static int plat_more_heap(size_t min, uint8_t **start, uint8_t **end) {
  static int given;
  (void)min;
  if (given) return 0;
  given = 1;
  *start = __heap_start;
  *end = __heap_end;
  return 1;
}
#endif

#elif defined(OJAY_RISCV_BAREMETAL)

/* RISC-V bare metal: the ESP32-C6 high-performance core (RV32IMAC; register
 * addresses and write protection keys are from ESP-IDF's public headers,
 * soc/esp32c6), or a generic RV32 core (OJAY_PLATFORM_RISCV_GENERIC, such as
 * QEMU's `virt` board, typically with an FPU for ilp32f / ilp32d). */

/* Symbols provided by the board linker script. */
extern uint8_t __heap_start[], __heap_end[];

/* Set by the trap handler when a semihosting call traps because no debugger
 * is attached; console output then goes to the USB Serial/JTAG port. */
volatile int __ojay_semihost_dead;

static int semihost(int op, void *arg) {
  register int a0 __asm__("a0") = op;
  register void *a1 __asm__("a1") = arg;
  /* The RISC-V semihosting sequence: uncompressed, in this exact order. */
  __asm__ volatile(
      ".balign 16\n"  /* (the three instructions on one page, or debuggers miss the call) */
      ".option push\n"
      ".option norvc\n"
      "slli x0, x0, 0x1f\n"
      "ebreak\n"
      "srai x0, x0, 7\n"
      ".option pop\n"
      : "+r"(a0)
      : "r"(a1)
      : "memory");
  return a0;
}

enum { SH_OPEN = 0x01, SH_WRITE = 0x05, SH_READ = 0x06, SH_GET_CMDLINE = 0x15, SH_EXIT = 0x18,
       SH_EXIT_EXTENDED = 0x20 };

#if defined(OJAY_PLATFORM_ESP32C6)
/* Espressif's OpenOCD does not map the ":tt" console name (it would create a
 * file of that name), but passes write handles through as host descriptors:
 * handle 1 is the debugger's stdout and 2 its stderr. */
static int sh_handle(int fd) { return fd == 0 || fd == 2 ? fd : 1; }
#else
/* The console as the semihosting spec names it (QEMU, OpenOCD): ":tt" opened
 * for reading (stdin), writing (stdout) or appending (stderr). */
static int sh_handles[3] = {-1, -1, -1};
static int sh_handle(int fd) {
  if (fd < 0 || fd > 2) fd = 1;
  if (sh_handles[fd] < 0) {
    static const char tt[] = ":tt";
    uintptr_t args[3] = {(uintptr_t)tt, fd == 0 ? 0u : fd == 1 ? 4u : 8u, 3};
    sh_handles[fd] = semihost(SH_OPEN, args);
  }
  return sh_handles[fd];
}

/* Without semihosting: the program's own console, if it has one. */
extern void __ojay_console_write(const uint8_t *data, int64_t len) __attribute__((weak));
extern int64_t __ojay_console_read(uint8_t *data, int64_t len) __attribute__((weak));
#endif

#if defined(OJAY_PLATFORM_ESP32C6)
/* USB Serial/JTAG controller: CDC-ACM console (e.g. /dev/ttyACM0). */
#define USJ_EP1 (*(volatile uint32_t *)0x6000F000u)
#define USJ_EP1_CONF (*(volatile uint32_t *)0x6000F004u)
#define USJ_WR_DONE (1u << 0)
#define USJ_IN_EP_DATA_FREE (1u << 1)
#define USJ_OUT_EP_DATA_AVAIL (1u << 2)

static int usj_dead;

static void usj_write(const uint8_t *p, int64_t n) {
  for (int64_t i = 0; i < n && !usj_dead; ++i) {
    uint32_t spins = 0;
    while (!(USJ_EP1_CONF & USJ_IN_EP_DATA_FREE)) {
      if (++spins > 500000) {  /* nobody is reading: stop trying */
        usj_dead = 1;
        return;
      }
    }
    USJ_EP1 = p[i];
  }
  USJ_EP1_CONF = USJ_WR_DONE;
}

#endif

static void plat_write(int fd, const void *buf, int64_t n) {
  if (n <= 0) return;
  if (!__ojay_semihost_dead) {
    uintptr_t args[3] = {(uintptr_t)sh_handle(fd), (uintptr_t)buf, (uintptr_t)n};
    semihost(SH_WRITE, args);
    if (!__ojay_semihost_dead) return;
  }
#if defined(OJAY_PLATFORM_ESP32C6)
  usj_write((const uint8_t *)buf, n);
#else
  if (__ojay_console_write) __ojay_console_write((const uint8_t *)buf, n);
#endif
}

#if defined(OJAY_PLATFORM_ESP32C6)
/* Waits for at least one byte from the host, then takes what has arrived (up
 * to n). The host's USB stack holds back what does not fit, so nothing is
 * lost. A terminal's Enter (CR, or CR LF) becomes "\n", and Ctrl-D ends the
 * input (reads then return 0). */
static int64_t usj_read(uint8_t *p, int64_t n) {
  static int after_cr;
  static int ended;
  if (ended) return 0;
  int64_t got = 0;
  while (got < n) {
    if (!(USJ_EP1_CONF & USJ_OUT_EP_DATA_AVAIL)) {
      if (got > 0) break;
      continue;
    }
    uint8_t c = (uint8_t)USJ_EP1;
    if (c == 4) {  /* Ctrl-D: the end of the input (this read's bytes come first) */
      ended = 1;
      break;
    }
    if (c == '\n' && after_cr) {
      after_cr = 0;
      continue;
    }
    after_cr = c == '\r';
    p[got++] = after_cr ? '\n' : c;
  }
  return got;
}
#endif

static int64_t plat_read(uint8_t *buf, int64_t n) {
  if (!__ojay_semihost_dead) {
    uintptr_t args[3] = {(uintptr_t)sh_handle(0), (uintptr_t)buf, (uintptr_t)n};
    int r = semihost(SH_READ, args);  /* the bytes not read */
    if (!__ojay_semihost_dead) return r < 0 || r > n ? -1 : n - r;
  }
#if defined(OJAY_PLATFORM_ESP32C6)
  return usj_read(buf, n);
#else
  return __ojay_console_read ? __ojay_console_read(buf, n) : -1;
#endif
}

__attribute__((noreturn)) static void plat_exit(int code) {
  if (!__ojay_semihost_dead) {
    uintptr_t args[2] = {0x20026, (uintptr_t)code};
    semihost(SH_EXIT_EXTENDED, args);
    semihost(SH_EXIT, (void *)(uintptr_t)(code == 0 ? 0x20026 : 0x20023));
  }
  for (;;) __asm__ volatile("wfi");
}

/* The heap is the RAM between .bss and the stack, given out once. */
static int plat_more_heap(size_t min, uint8_t **start, uint8_t **end) {
  static int given;
  (void)min;
  if (given) return 0;
  given = 1;
  *start = __heap_start;
  *end = __heap_end;
  return 1;
}

#elif defined(OJAY_PLATFORM_LINUX_HOSTED)

long write(int fd, const void *buf, size_t n);
void *malloc(size_t n);
void *realloc(void *p, size_t n);
void free(void *p);
__attribute__((noreturn)) void exit(int code);

static void plat_write(int fd, const void *buf, int64_t n) {
  const uint8_t *p = (const uint8_t *)buf;
  while (n > 0) {
    long r = write(fd, p, (size_t)n);
    if (r <= 0) return;
    p += r;
    n -= r;
  }
}
__attribute__((noreturn)) static void plat_exit(int code) { exit(code); }
long read(int fd, void *buf, size_t n);
static int64_t plat_read(uint8_t *buf, int64_t n) {
  long r = read(0, buf, (size_t)n);
  return r < 0 ? -1 : r;
}
struct Heap;
__attribute__((noreturn)) static void heap_out_of_memory(struct Heap *h, int64_t n);
static void *plat_alloc(int64_t size) {
  void *p = size < 0 ? 0 : malloc(size > 0 ? (size_t)size : 1);
  if (!p) heap_out_of_memory(0, size);
  return p;
}
static void plat_free(void *p) { free(p); }
int posix_memalign(void **p, size_t align, size_t n);
static void *plat_alloc_aligned(int64_t size, int64_t align) {
  if (align <= 16) return plat_alloc(size);
  void *p = 0;
  if (size < 0 || posix_memalign(&p, (size_t)align, size > 0 ? (size_t)size : 1) != 0) heap_out_of_memory(0, size);
  return p;
}
static void *plat_realloc(void *p, int64_t size) {
  void *q = size < 0 ? 0 : realloc(p, size > 0 ? (size_t)size : 1);
  if (!q) heap_out_of_memory(0, size);
  return q;
}

#else
#error "define one of the OJAY_PLATFORM_* macros"
#endif

#if !defined(OJAY_PLATFORM_LINUX_HOSTED)
/* The default heap (see "Heap" below). */
static void *plat_alloc(int64_t n);
static void *plat_alloc_aligned(int64_t n, int64_t align);
static void plat_free(void *p);
static void *plat_realloc(void *p, int64_t n);
#endif

/* ------------------------------------------------------------------------ */
/* Output buffers                                                            */

typedef struct {
  int fd;       /* >= 0: flush to this fd; < 0: grow in heap */
  uint8_t *buf;
  int64_t len, cap;
  int64_t total;
  uint8_t local[1024];
} Out;

static void out_init_fd(Out *o, int fd) {
  o->fd = fd;
  o->buf = o->local;
  o->len = 0;
  o->cap = (int64_t)sizeof(o->local);
  o->total = 0;
}

static void out_init_heap(Out *o) {
  o->fd = -1;
  o->buf = o->local;
  o->len = 0;
  o->cap = (int64_t)sizeof(o->local);
  o->total = 0;
}

static void out_flush(Out *o) {
  if (o->fd >= 0 && o->len) {
    plat_write(o->fd, o->buf, o->len);
    o->len = 0;
  }
}

static void out_bytes(Out *o, const void *data, int64_t n) {
  const uint8_t *p = (const uint8_t *)data;
  o->total += n;
  while (n > 0) {
    if (o->len == o->cap) {
      if (o->fd >= 0) {
        out_flush(o);
      } else {
        int64_t ncap = o->cap * 2;
        uint8_t *nb = (uint8_t *)plat_alloc(ncap);
        for (int64_t i = 0; i < o->len; ++i) nb[i] = o->buf[i];
        if (o->buf != o->local) plat_free(o->buf);
        o->buf = nb;
        o->cap = ncap;
      }
    }
    int64_t room = o->cap - o->len;
    int64_t k = n < room ? n : room;
    for (int64_t i = 0; i < k; ++i) o->buf[o->len + i] = p[i];
    o->len += k;
    p += k;
    n -= k;
  }
}

static void out_cstr(Out *o, const char *s) {
  int64_t n = 0;
  while (s[n]) ++n;
  out_bytes(o, s, n);
}

static void out_u64(Out *o, uint64_t v) {
  char tmp[24];
  int i = 24;
  do {
    uint64_t q = v / 10;
    tmp[--i] = (char)('0' + (v - q * 10));
    v = q;
  } while (v);
  out_bytes(o, tmp + i, 24 - i);
}

static void out_s64(Out *o, int64_t v) {
  if (v < 0) {
    out_bytes(o, "-", 1);
    out_u64(o, (uint64_t)0 - (uint64_t)v);
  } else {
    out_u64(o, (uint64_t)v);
  }
}

static void out_hex(Out *o, uint64_t v) {
  char tmp[16];
  int i = 16;
  do {
    tmp[--i] = "0123456789abcdef"[v & 15];
    v >>= 4;
  } while (v);
  out_bytes(o, "0x", 2);
  out_bytes(o, tmp + i, 16 - i);
}

static void out_f64(Out *o, double x) {
  if (x != x) {
    out_cstr(o, "NaN");
    return;
  }
  if (x < 0 || (x == 0 && 1.0 / x < 0)) {
    out_bytes(o, "-", 1);
    x = -x;
  }
  if (x > 1.7976931348623157e308) {
    out_cstr(o, "inf");
    return;
  }
  int exp10 = 0;
  if (x >= 1e15) {
    while (x >= 10.0) {
      x /= 10.0;
      ++exp10;
    }
  }
  /* 6 digits after the decimal point, then trailing zeros are removed. */
  uint64_t ip = (uint64_t)x;
  double frac = x - (double)ip;
  uint64_t fp = (uint64_t)(frac * 1000000.0 + 0.5);
  if (fp >= 1000000) {
    ip += 1;
    fp -= 1000000;
  }
  out_u64(o, ip);
  if (fp) {
    char digits[6];
    for (int i = 5; i >= 0; --i) {
      uint64_t q = fp / 10;
      digits[i] = (char)('0' + (fp - q * 10));
      fp = q;
    }
    int n = 6;
    while (n > 0 && digits[n - 1] == '0') --n;
    out_bytes(o, ".", 1);
    out_bytes(o, digits, n);
  }
  if (exp10) {
    out_cstr(o, "e+");
    out_u64(o, (uint64_t)exp10);
  }
}

/* Values printed may sit at any address (members of #no_padding structs):
   they are read with memcpy, which compiles to plain loads where that is safe. */
#define LOAD(T, p) ({ T load_tmp_; __builtin_memcpy(&load_tmp_, (p), sizeof load_tmp_); load_tmp_; })

static int64_t read_int(const void *p, int64_t size, int is_signed) {
  switch (size) {
    case 1: return is_signed ? (int64_t)LOAD(int8_t, p) : (int64_t)LOAD(uint8_t, p);
    case 2: return is_signed ? (int64_t)LOAD(int16_t, p) : (int64_t)LOAD(uint16_t, p);
    case 4: return is_signed ? (int64_t)LOAD(int32_t, p) : (int64_t)LOAD(uint32_t, p);
    default: return LOAD(int64_t, p);
  }
}

static void print_value(Out *o, const OTypeInfo *t, const void *v, int depth);

static void print_enum(Out *o, const OTypeInfo *ti, const void *v) {
  const OTypeInfoEnum *t = (const OTypeInfoEnum *)ti;
  int is_signed = t->internal_type->is_signed;
  int64_t val = read_int(v, ti->runtime_size, is_signed);
  int64_t n = t->values.count;
  if (!(t->enum_type_flags & TI_ENUM_FLAGS)) {
    for (int64_t i = 0; i < n; ++i) {
      if (t->values.data[i] == val) {
        out_bytes(o, t->names.data[i].data, t->names.data[i].count);
        return;
      }
    }
    out_s64(o, val);
    return;
  }
  /* enum_flags */
  if (val == 0) {
    for (int64_t i = 0; i < n; ++i)
      if (t->values.data[i] == 0) {
        out_bytes(o, t->names.data[i].data, t->names.data[i].count);
        return;
      }
    out_cstr(o, "0");
    return;
  }
  uint64_t rest = (uint64_t)val;
  int first = 1;
  for (int64_t i = 0; i < n; ++i) {
    uint64_t m = (uint64_t)t->values.data[i];
    if (m && (rest & m) == m) {
      if (!first) out_cstr(o, " | ");
      out_bytes(o, t->names.data[i].data, t->names.data[i].count);
      rest &= ~m;
      first = 0;
    }
  }
  if (rest) {
    if (!first) out_cstr(o, " | ");
    out_u64(o, rest);
  }
}

/* A type's name, as the compiler writes it (s64, *Node, [..]u8, (s32) -> bool, ...). */
static void print_type_name(Out *o, const OTypeInfo *t, int depth) {
  if (!t) {
    out_cstr(o, "(null type)");
    return;
  }
  if (depth > 16) {
    out_cstr(o, "...");
    return;
  }
  switch (t->type) {
    case TI_INTEGER:
      out_cstr(o, ((const OTypeInfoInteger *)t)->is_signed ? "s" : "u");
      out_u64(o, (uint64_t)t->runtime_size * 8);
      return;
    case TI_FLOAT: out_cstr(o, t->runtime_size == 4 ? "float32" : "float64"); return;
    case TI_BOOL: out_cstr(o, "bool"); return;
    case TI_STRING: out_cstr(o, "string"); return;
    case TI_VOID: out_cstr(o, "void"); return;
    case TI_ANY: out_cstr(o, "Any"); return;
    case TI_TYPE: out_cstr(o, "Type"); return;
    case TI_CODE: out_cstr(o, "Code"); return;
    case TI_POLYMORPHIC_VARIABLE: {
      const OTypeInfoPolyVar *v = (const OTypeInfoPolyVar *)t;
      int word = 1; /* `$T`; a pattern (`[N] $T`) as written */
      for (int64_t i = 0; i < v->name.count; ++i) {
        uint8_t c = v->name.data[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) word = 0;
      }
      if (word) out_cstr(o, "$");
      out_bytes(o, v->name.data, v->name.count);
      return;
    }
    case TI_OVERLOAD_SET: {
      const OTypeInfoOverloadSet *s = (const OTypeInfoOverloadSet *)t;
      out_cstr(o, "overloads of (");
      for (int64_t i = 0; i < s->entries.count; ++i) {
        if (i) out_cstr(o, ", ");
        print_type_name(o, s->entries.data[i], depth + 1);
      }
      out_cstr(o, ")");
      return;
    }
    case TI_POINTER:
      out_cstr(o, "*");
      print_type_name(o, ((const OTypeInfoPointer *)t)->pointer_to, depth + 1);
      return;
    case TI_ARRAY: {
      const OTypeInfoArray *a = (const OTypeInfoArray *)t;
      if (a->array_type == TI_ARRAY_FIXED) {
        out_cstr(o, "[");
        out_s64(o, a->array_count);
        out_cstr(o, "]");
      } else {
        out_cstr(o, a->array_type == TI_ARRAY_VIEW ? "[]" : "[..]");
      }
      print_type_name(o, a->element_type, depth + 1);
      return;
    }
    case TI_STRUCT: {
      const OTypeInfoStruct *st = (const OTypeInfoStruct *)t;
      out_bytes(o, st->name.data, st->name.count);
      return;
    }
    case TI_ENUM: {
      const OTypeInfoEnum *e = (const OTypeInfoEnum *)t;
      out_bytes(o, e->name.data, e->name.count);
      return;
    }
    case TI_VARIANT: {
      const OTypeInfoVariant *d = (const OTypeInfoVariant *)t;
      out_bytes(o, d->name.data, d->name.count);
      return;
    }
    case TI_PROCEDURE: {
      const OTypeInfoProcedure *p = (const OTypeInfoProcedure *)t;
      out_cstr(o, "(");
      for (int64_t i = 0; i < p->argument_types.count; ++i) {
        const OTypeInfo *a = p->argument_types.data[i];
        if (i) out_cstr(o, ", ");
        if ((p->procedure_flags & TI_PROC_VARARGS) && i + 1 == p->argument_types.count && a->type == TI_ARRAY) {
          out_cstr(o, "..");
          a = ((const OTypeInfoArray *)a)->element_type;
        }
        print_type_name(o, a, depth + 1);
      }
      out_cstr(o, ")");
      for (int64_t i = 0; i < p->return_types.count; ++i) {
        out_cstr(o, i ? ", " : " -> ");
        print_type_name(o, p->return_types.data[i], depth + 1);
      }
      if (p->procedure_flags & TI_PROC_C_CALL) out_cstr(o, " #c_call");
      return;
    }
    default: out_cstr(o, "(unknown type)"); return;
  }
}

/* The members of a struct, or the first of a union. Anonymous struct and
   union members (no name) are shown inline, as members of the enclosing one.
   Constants are skipped; members that overlap (#place) are all shown, each
   read from its own offset. */
static void print_members(Out *o, const OTypeInfo *ti, const void *v, int depth, int *first) {
  const OTypeInfoStruct *t = (const OTypeInfoStruct *)ti;
  int64_t n = t->members.count;
  int union_ = (t->textual_flags & TI_STRUCT_UNION) != 0; /* unions: first member */
  for (int64_t i = 0; i < n; ++i) {
    const OTypeInfoMember *m = &t->members.data[i];
    if ((m->flags & TI_MEMBER_CONSTANT) || m->type->type == TI_VOID) continue; /* constants, void markers */
    const uint8_t *p = (const uint8_t *)v + m->offset_in_bytes;
    if (m->name.count == 0 && m->type->type == TI_STRUCT) {
      print_members(o, m->type, p, depth, first);
      if (union_) return;
      continue;
    }
    if (!*first) out_cstr(o, ", ");
    *first = 0;
    print_value(o, m->type, p, depth + 1);
    if (union_) return;
  }
}

static void print_value(Out *o, const OTypeInfo *t, const void *v, int depth) {
  if (depth > 32) {
    out_cstr(o, "...");
    return;
  }
  switch (t->type) {
    case TI_VOID: out_cstr(o, "void"); return;
    case TI_BOOL: out_cstr(o, *(const uint8_t *)v ? "true" : "false"); return;
    case TI_INTEGER:
      if (((const OTypeInfoInteger *)t)->is_signed) out_s64(o, read_int(v, t->runtime_size, 1));
      else if (t->runtime_size == 8) out_u64(o, LOAD(uint64_t, v));
      else out_u64(o, (uint64_t)read_int(v, t->runtime_size, 0));
      return;
    case TI_FLOAT:
      out_f64(o, t->runtime_size == 4 ? (double)LOAD(float, v) : LOAD(double, v));
      return;
    case TI_STRING: {
      OString s = LOAD(OString, v);
      out_bytes(o, s.data, s.count);
      return;
    }
    case TI_POINTER:
    case TI_PROCEDURE: {
      uintptr_t p = LOAD(uintptr_t, v);
      if (!p) out_cstr(o, "null");
      else out_hex(o, (uint64_t)p);
      return;
    }
    case TI_ARRAY: {
      const OTypeInfoArray *at = (const OTypeInfoArray *)t;
      int64_t count;
      const uint8_t *data;
      if (at->array_type == TI_ARRAY_FIXED) {
        count = at->array_count;
        data = (const uint8_t *)v;
      } else {
        OString view = LOAD(OString, v); /* same layout as a view */
        count = view.count;
        data = view.data;
      }
      out_bytes(o, "[", 1);
      for (int64_t i = 0; i < count; ++i) {
        if (i) out_cstr(o, ", ");
        print_value(o, at->element_type, data + i * at->element_type->runtime_size, depth + 1);
      }
      out_bytes(o, "]", 1);
      return;
    }
    case TI_STRUCT: {
      out_bytes(o, "{", 1);
      int first = 1;
      print_members(o, t, v, depth, &first);
      out_bytes(o, "}", 1);
      return;
    }
    case TI_ENUM: print_enum(o, t, v); return;
    case TI_VARIANT: print_value(o, ((const OTypeInfoVariant *)t)->variant_of, v, depth); return;
    case TI_ANY: {
      OAny a = LOAD(OAny, v);
      print_value(o, a.type, a.value, depth + 1);
      return;
    }
    case TI_TYPE: print_type_name(o, LOAD(const OTypeInfo *, v), 0); return;
    default: out_cstr(o, "(unknown)"); return;
  }
}

static void format(Out *o, const uint8_t *fmt, int64_t len, const OAny *args, int64_t n) {
  int64_t next = 0;
  int64_t start = 0;
  for (int64_t i = 0; i < len; ++i) {
    if (fmt[i] != '%') continue;
    out_bytes(o, fmt + start, i - start);
    if (i + 1 < len && fmt[i + 1] == '%') {
      out_bytes(o, "%", 1);
      ++i;
    } else if (next < n) {
      print_value(o, args[next].type, args[next].value, 0);
      ++next;
    } else {
      out_bytes(o, "%", 1);
    }
    start = i + 1;
  }
  out_bytes(o, fmt + start, len - start);
}

/* ------------------------------------------------------------------------ */
/* Entry points called by generated code                                     */

/* ------------------------------------------------------------------------ */
/* Preemption lock (bare metal)                                              */
/*                                                                           */
/* With time slicing on (the Thread module), a thread can be switched out at  */
/* any instruction. Code that must not be (the heap, the console, the Thread  */
/* module's run ring) runs between preempt_off and preempt_on: a time slice   */
/* that ends meanwhile switches threads at preempt_on instead. The count     */
/* only changes while its holder runs, so a plain increment is enough.       */

#if defined(OJAY_RTOS)
/* Under an RTOS: the RTOS's scheduler lock. */
#define preempt_off __ojay_rtos_lock
#define preempt_on __ojay_rtos_unlock
#elif defined(OJAY_PLATFORM_CORTEXM) || defined(OJAY_RISCV_BAREMETAL)
volatile uint32_t __ojay_preempt_lock;
volatile uint32_t __ojay_preempt_pending;
void __ojay_task_yield(void);
void __ojay_preempt_off(void) {
  __ojay_preempt_lock = __ojay_preempt_lock + 1;
  __asm__ volatile("" ::: "memory");
}
void __ojay_preempt_on(void) {
  __asm__ volatile("" ::: "memory");
  uint32_t n = __ojay_preempt_lock - 1;
  __ojay_preempt_lock = n;
  if (n == 0 && __ojay_preempt_pending) {
    __ojay_preempt_pending = 0;
    __ojay_task_yield();
  }
}
#define preempt_off __ojay_preempt_off
#define preempt_on __ojay_preempt_on
#else
static inline void preempt_off(void) {}
static inline void preempt_on(void) {}
#endif

/* ------------------------------------------------------------------------ */
/* Heap errors                                                               */

/* ------------------------------------------------------------------------ */
/* Heap                                                                      */
/*                                                                           */
/* A first-fit allocator with boundary tags. It is the default heap on the   */
/* platforms without libc, over the memory that plat_more_heap() gives (bare */
/* metal: all RAM between .bss and the stack; freestanding Linux: mmap'ed    */
/* chunks, each an arena of its own), and on every platform the separate     */
/* heaps that CREATE_HEAP makes (see "Separate heaps" below).                */
/*                                                                           */
/* Every block starts with a two-word header: the size of the previous block */
/* (valid only while that one is free) and this block's size with two flag   */
/* bits, INUSE and PREV_INUSE. Sizes include the header and are multiples of */
/* HEAP_ALIGN (8 bytes on 32-bit targets, 16 on 64-bit), so payloads are     */
/* HEAP_ALIGN-aligned. Free blocks are on doubly linked lists (links in the  */
/* payload), one per size class (bin k: sizes 2^k to 2^(k+1)-1), and are     */
/* merged with free neighbours as soon as they are freed, so no two free     */
/* blocks are ever adjacent. Each arena ends with a zero-size INUSE fence    */
/* header, so merging never runs off its end. Allocation searches the bin   */
/* of the request's size first fit, then takes the first block of the next  */
/* non-empty bin (all of which fit), so it does not walk past many small     */
/* free blocks; it splits off the rest when that is big enough to be a      */
/* block. realloc grows in place into a free successor when it can, and     */
/* shrinks in place.                                                         */
/*                                                                           */
/* free() and realloc() check the block they are given (in one of the heap's */
/* arenas, aligned, in use, consistent with its neighbour) and stop the      */
/* program on a bad or double free. Running out of memory stops the program  */
/* too, with a message giving the request and the heap's state.              */

typedef struct HeapBlock {
  size_t prev_size;
  size_t head; /* size | HEAP_INUSE | HEAP_PREV_INUSE */
  struct HeapBlock *next, *prev; /* free blocks only */
} HeapBlock;

#define HEAP_ALIGN (2 * sizeof(size_t))
#define HEAP_HDR (2 * sizeof(size_t))
#define HEAP_MIN_BLOCK ((sizeof(HeapBlock) + HEAP_ALIGN - 1) & ~(HEAP_ALIGN - 1))
#define HEAP_INUSE ((size_t)1)
#define HEAP_PREV_INUSE ((size_t)2)
#define HEAP_FLAGS (HEAP_INUSE | HEAP_PREV_INUSE)
#if defined(OJAY_PLATFORM_CORTEXM) || defined(OJAY_RISCV_BAREMETAL)
#define HEAP_MAX_ARENAS 16
#else
#define HEAP_MAX_ARENAS 64
#endif
#define HEAP_BINS (8 * sizeof(size_t))
#define HEAP_MAGIC 0x48454150u /* "HEAP": a live separate heap */

typedef struct HeapArena {
  uint8_t *start, *end; /* end: the fence header */
  void *chunk;          /* separate heaps: the default-heap block to give back (null: none) */
} HeapArena;

typedef struct Heap {
  HeapBlock *bins[HEAP_BINS];
  size_t bin_mask; /* bit k set: bins[k] is not empty */
  size_t total, free_bytes;
  int narenas, max_arenas;
  /* Separate heaps only. */
  uint32_t magic;
  size_t grow;     /* the least size of further chunks (0: a given region, which does not grow) */
  void *self;      /* the default-heap block holding this struct (null: in a given region) */
#if defined(OJAY_PLATFORM_LINUX_HOSTED)
  volatile int lock; /* POSIX threads may share a heap */
#endif
  HeapArena *arenas; /* max_arenas of them (for a separate heap, right after this struct) */
} Heap;

#if defined(OJAY_OWN_HEAP)
static HeapArena default_heap_arenas[HEAP_MAX_ARENAS];
static Heap default_heap = {.max_arenas = HEAP_MAX_ARENAS, .arenas = default_heap_arenas};
#define HEAP_IS_DEFAULT(h) ((h) == &default_heap)
#else
#define HEAP_IS_DEFAULT(h) 0
#endif

static size_t blk_size(const HeapBlock *b) { return b->head & ~HEAP_FLAGS; }
static HeapBlock *blk_next(HeapBlock *b) { return (HeapBlock *)((uint8_t *)b + blk_size(b)); }
static void *blk_payload(HeapBlock *b) { return (uint8_t *)b + HEAP_HDR; }

/* The size class of a block of `size` bytes: floor(log2(size)). */
static unsigned heap_bin(size_t size) {
  return (unsigned)(8 * sizeof(size_t) - 1) - (unsigned)(sizeof(size_t) == 8 ? __builtin_clzll((unsigned long long)size)
                                                                             : __builtin_clz((unsigned)size));
}

static void heap_link(Heap *h, HeapBlock *b) {
  unsigned k = heap_bin(blk_size(b));
  b->prev = 0;
  b->next = h->bins[k];
  if (b->next) b->next->prev = b;
  h->bins[k] = b;
  h->bin_mask |= (size_t)1 << k;
  h->free_bytes += blk_size(b);
}

static void heap_unlink(Heap *h, HeapBlock *b) {
  unsigned k = heap_bin(blk_size(b));
  if (b->prev) b->prev->next = b->next;
  else h->bins[k] = b->next;
  if (b->next) b->next->prev = b->prev;
  if (!h->bins[k]) h->bin_mask &= ~((size_t)1 << k);
  h->free_bytes -= blk_size(b);
}

/* A free block of at least `need` bytes, or null. */
static HeapBlock *heap_find(Heap *h, size_t need) {
  unsigned k = heap_bin(need);
  for (HeapBlock *b = h->bins[k]; b; b = b->next)
    if (blk_size(b) >= need) return b;
  size_t higher = k + 1 < HEAP_BINS ? h->bin_mask & ~(((size_t)2 << k) - 1) : 0;
  if (!higher) return 0;
  unsigned j = (unsigned)(sizeof(size_t) == 8 ? __builtin_ctzll((unsigned long long)higher)
                                              : __builtin_ctz((unsigned)higher));
  return h->bins[j];
}

/* Makes `b` (not on the free list, flags of its own as given) free and puts
 * it on the list; its neighbours must not be free. */
static void heap_make_free(Heap *h, HeapBlock *b, size_t size) {
  b->head = size | HEAP_PREV_INUSE;
  HeapBlock *n = blk_next(b);
  n->prev_size = size;
  n->head &= ~HEAP_PREV_INUSE;
  heap_link(h, b);
}

/* Frees the block at `b` of `size` bytes (its own flags are ignored; its
 * predecessor is in use), merging it with a free successor. */
static void heap_release_tail(Heap *h, HeapBlock *b, size_t size) {
  HeapBlock *n = (HeapBlock *)((uint8_t *)b + size);
  if (!(n->head & HEAP_INUSE)) {
    heap_unlink(h, n);
    size += blk_size(n);
  }
  heap_make_free(h, b, size);
}

/* Shrinks in-use block `b` to `need` bytes if the rest can be a block. */
static void heap_trim(Heap *h, HeapBlock *b, size_t need) {
  size_t size = blk_size(b);
  if (size - need < HEAP_MIN_BLOCK) return;
  b->head = need | (b->head & HEAP_FLAGS);
  heap_release_tail(h, (HeapBlock *)((uint8_t *)b + need), size - need);
}

/* Makes [start, end) an arena of `h` (one free block and the fence). */
static int heap_arena_init(Heap *h, uint8_t *start, uint8_t *end, void *chunk) {
  start = (uint8_t *)(((uintptr_t)start + HEAP_ALIGN - 1) & ~(uintptr_t)(HEAP_ALIGN - 1));
  end = (uint8_t *)((uintptr_t)end & ~(uintptr_t)(HEAP_ALIGN - 1)) - HEAP_HDR;
  if (h->narenas == h->max_arenas || end <= start || (size_t)(end - start) < HEAP_MIN_BLOCK) return 0;
  HeapBlock *fence = (HeapBlock *)end;
  fence->head = HEAP_INUSE;
  h->arenas[h->narenas].start = start;
  h->arenas[h->narenas].end = end;
  h->arenas[h->narenas].chunk = chunk;
  ++h->narenas;
  h->total += (size_t)(end - start);
  heap_make_free(h, (HeapBlock *)start, (size_t)(end - start));
  return 1;
}

static void *chunk_alloc(size_t n);
static void chunk_free(void *p);

/* More memory for `h`, room for a block of `min` bytes at least. */
static int heap_add_arena(Heap *h, size_t min) {
  size_t want = min + 2 * HEAP_HDR + HEAP_ALIGN;
  if (h->narenas == h->max_arenas) return 0;
#if defined(OJAY_OWN_HEAP)
  if (HEAP_IS_DEFAULT(h)) {
    uint8_t *start, *end;
    return plat_more_heap(want, &start, &end) && heap_arena_init(h, start, end, 0);
  }
#endif
  if (!h->grow) return 0;
  if (want < h->grow) want = h->grow;
  if (want < h->total && h->total <= SIZE_MAX / 4) want = h->total; /* chunks double the heap */
  uint8_t *chunk = (uint8_t *)chunk_alloc(want);
  if (!chunk) return 0;
  if (heap_arena_init(h, chunk, chunk + want, chunk)) return 1;
  chunk_free(chunk);
  return 0;
}

static size_t heap_largest_free(Heap *h) {
  size_t m = 0;
  for (unsigned k = 0; k < HEAP_BINS; ++k)
    for (HeapBlock *b = h->bins[k]; b; b = b->next)
      if (blk_size(b) > m) m = blk_size(b);
  return m > HEAP_HDR ? m - HEAP_HDR : 0;
}

/* The block size for a request of `n` bytes, or 0 if it is too big. */
static size_t heap_need(int64_t n) {
  if (n < 0 || (uint64_t)n > (uint64_t)(SIZE_MAX / 2)) return 0;
  size_t need = ((size_t)n + HEAP_HDR + HEAP_ALIGN - 1) & ~(HEAP_ALIGN - 1);
  return need < HEAP_MIN_BLOCK ? HEAP_MIN_BLOCK : need;
}

__attribute__((noreturn)) static void heap_out_of_memory(Heap *h, int64_t n);
__attribute__((noreturn)) static void heap_bad_pointer(const char *what, void *p);

/* A block of `n` bytes, or null (`n` too big, or no memory left). */
static void *heap_try_alloc(Heap *h, int64_t n) {
  size_t need = heap_need(n);
  if (!need) return 0;
  for (;;) {
    HeapBlock *b = heap_find(h, need);
    if (b) {
      heap_unlink(h, b);
      b->head |= HEAP_INUSE;
      blk_next(b)->head |= HEAP_PREV_INUSE;
      heap_trim(h, b, need);
      return blk_payload(b);
    }
    if (!heap_add_arena(h, need)) return 0;
  }
}

static void *heap_alloc(Heap *h, int64_t n) {
  void *p = heap_try_alloc(h, n);
  if (!p) heap_out_of_memory(h, n);
  return p;
}

/* A block whose payload is `align`-aligned (a power of two above HEAP_ALIGN):
 * the first free block with room for it after a gap that is big enough to be
 * a free block of its own (or no gap at all). free() takes it as usual. */
static void *heap_alloc_aligned(Heap *h, int64_t n, int64_t align) {
  if (align <= (int64_t)HEAP_ALIGN) return heap_alloc(h, n);
  size_t need = heap_need(n);
  if (!need || (uint64_t)align > (uint64_t)(SIZE_MAX / 4)) heap_out_of_memory(h, n);
  uintptr_t a = (uintptr_t)align;
  for (;;) {
    for (unsigned k = heap_bin(need); k < HEAP_BINS; ++k)
    for (HeapBlock *b = h->bins[k]; b; b = b->next) {
      uintptr_t start = (uintptr_t)b, end = start + blk_size(b);
      uintptr_t p = (start + HEAP_HDR + a - 1) & ~(a - 1);
      while (p - HEAP_HDR != start && p - HEAP_HDR - start < HEAP_MIN_BLOCK) p += a;
      if (p - HEAP_HDR + need > end) continue;
      heap_unlink(h, b);
      HeapBlock *nb = (HeapBlock *)(p - HEAP_HDR);
      size_t gap = (size_t)((uintptr_t)nb - start);
      nb->head = (blk_size(b) - gap) | HEAP_INUSE | HEAP_PREV_INUSE;
      if (gap) heap_make_free(h, b, gap); /* the gap stays free; nb's PREV_INUSE is cleared */
      blk_next(nb)->head |= HEAP_PREV_INUSE;
      heap_trim(h, nb, need);
      return blk_payload(nb);
    }
    if (!heap_add_arena(h, need + (size_t)align + HEAP_MIN_BLOCK)) heap_out_of_memory(h, n);
  }
}

/* The arena of `h` that payload `p` would be in, or -1. */
static int heap_arena_of(Heap *h, const void *p) {
  const uint8_t *q = (const uint8_t *)p;
  for (int i = 0; i < h->narenas; ++i)
    if (q >= h->arenas[i].start + HEAP_HDR && q < h->arenas[i].end) return i;
  return -1;
}

/* Whether payload `p` is an in-use block of `h`. */
static int heap_check_block(Heap *h, void *p, int i) {
  if (i < 0 || ((uintptr_t)p & (HEAP_ALIGN - 1))) return 0;
  HeapBlock *b = (HeapBlock *)((uint8_t *)p - HEAP_HDR);
  size_t size = blk_size(b);
  return (b->head & HEAP_INUSE) && size >= HEAP_MIN_BLOCK && size <= (size_t)(h->arenas[i].end - (uint8_t *)b) &&
         (blk_next(b)->head & HEAP_PREV_INUSE);
}

/* The block of payload `p`, checked to be an in-use block of `h`. */
static HeapBlock *heap_block_of(Heap *h, void *p, const char *what) {
  if (!heap_check_block(h, p, heap_arena_of(h, p))) heap_bad_pointer(what, p);
  return (HeapBlock *)((uint8_t *)p - HEAP_HDR);
}

static void heap_free(Heap *h, void *p) {
  if (!p) return;
  HeapBlock *b = heap_block_of(h, p, "free");
  size_t size = blk_size(b);
  if (!(b->head & HEAP_PREV_INUSE)) { /* merge with the free predecessor */
    HeapBlock *prev = (HeapBlock *)((uint8_t *)b - b->prev_size);
    heap_unlink(h, prev);
    size += blk_size(prev);
    b = prev;
  }
  heap_release_tail(h, b, size);
}

void *memcpy(void *dst, const void *src, size_t n);

static void *heap_realloc(Heap *h, void *p, int64_t n) {
  if (!p) return heap_alloc(h, n);
  HeapBlock *b = heap_block_of(h, p, "realloc");
  size_t need = heap_need(n);
  if (!need) heap_out_of_memory(h, n);
  size_t size = blk_size(b);
  if (need > size) { /* grow into a free successor */
    HeapBlock *next = blk_next(b);
    if (!(next->head & HEAP_INUSE) && size + blk_size(next) >= need) {
      heap_unlink(h, next);
      size += blk_size(next);
      b->head = size | (b->head & HEAP_FLAGS);
      blk_next(b)->head |= HEAP_PREV_INUSE;
    }
  }
  if (need <= size) {
    heap_trim(h, b, need);
    return p;
  }
  void *q = heap_alloc(h, n);
  memcpy(q, p, size - HEAP_HDR);
  heap_free(h, p);
  return q;
}

#if defined(OJAY_RTOS)
/* Under an RTOS the default heap is the RTOS's (pvPortMalloc / k_malloc
 * through the glue; they are thread-safe). Each block starts with a header
 * giving its size, for realloc, and how far it is from the start of what the
 * RTOS gave (more than the header for blocks aligned beyond 8 bytes). Running
 * out of memory stops the program, as with the runtime's own heap. */
typedef struct {
  uint32_t size, offset;
} RtosBlock;

static void *rtos_try_alloc(int64_t n, int64_t align) {
  if (align < 8) align = 8;
  if (n < 0 || n > 0x7FFF0000 || align > 0x10000 || (align & (align - 1))) return 0;
  uint8_t *raw = (uint8_t *)__ojay_rtos_malloc((size_t)n + sizeof(RtosBlock) + (size_t)align - 1);
  if (!raw) return 0;
  uintptr_t p = ((uintptr_t)raw + sizeof(RtosBlock) + (uintptr_t)align - 1) & ~(uintptr_t)(align - 1);
  RtosBlock *b = (RtosBlock *)p - 1;
  b->size = (uint32_t)n;
  b->offset = (uint32_t)(p - (uintptr_t)raw);
  return (void *)p;
}
__attribute__((noreturn)) static void rtos_out_of_memory(int64_t n) {
  Out o;
  out_init_fd(&o, 2);
  out_cstr(&o, "Out of memory: cannot allocate ");
  out_s64(&o, n);
  out_cstr(&o, " bytes (the RTOS heap).\n");
  out_flush(&o);
  plat_exit(1);
}
static void *plat_alloc_aligned(int64_t n, int64_t align) {
  void *r = rtos_try_alloc(n, align);
  if (!r) rtos_out_of_memory(n);
  return r;
}
static void *plat_alloc(int64_t n) { return plat_alloc_aligned(n, 8); }
static void plat_free(void *p) {
  if (!p) return;
  __ojay_rtos_free((uint8_t *)p - ((RtosBlock *)p - 1)->offset);
}
static void *plat_realloc(void *p, int64_t n) {
  if (!p) return plat_alloc(n);
  uint32_t size = ((RtosBlock *)p - 1)->size;
  if (n >= 0 && (uint64_t)n <= size) return p;  /* (shrinks in place) */
  uint8_t *q = (uint8_t *)plat_alloc(n);
  for (uint32_t i = 0; i < size; ++i) q[i] = ((uint8_t *)p)[i];
  plat_free(p);
  return q;
}
/* Separate heaps take their chunks from the RTOS heap. */
static void *chunk_alloc(size_t n) { return n > 0x7FFF0000u ? 0 : rtos_try_alloc((int64_t)n, 8); }
static void chunk_free(void *p) { plat_free(p); }
#elif !defined(OJAY_PLATFORM_LINUX_HOSTED)
/* (Each between preempt_off and preempt_on: see "Preemption lock".) */
static void *plat_alloc(int64_t n) {
  preempt_off();
  void *r = heap_alloc(&default_heap, n);
  preempt_on();
  return r;
}
static void *plat_alloc_aligned(int64_t n, int64_t align) {
  preempt_off();
  void *r = heap_alloc_aligned(&default_heap, n, align);
  preempt_on();
  return r;
}
static void plat_free(void *p) {
  preempt_off();
  heap_free(&default_heap, p);
  preempt_on();
}
static void *plat_realloc(void *p, int64_t n) {
  preempt_off();
  void *r = heap_realloc(&default_heap, p, n);
  preempt_on();
  return r;
}
static void *chunk_alloc(size_t n) {
  preempt_off();
  void *r = heap_try_alloc(&default_heap, (int64_t)n);
  preempt_on();
  return r;
}
static void chunk_free(void *p) {
  preempt_off();
  heap_free(&default_heap, p);
  preempt_on();
}
#else
static void *chunk_alloc(size_t n) { return malloc(n); }
static void chunk_free(void *p) { free(p); }
#endif

/* ---- Separate heaps (Allocator_Mode.CREATE_HEAP / DESTROY_HEAP).
 *
 * A separate heap is an instance of the allocator above with its own free
 * lists and arenas; its allocator data is its `Heap`. Made from a given
 * region (CREATE_HEAP with old_memory = the region and size = its bytes),
 * the Heap struct sits at the region's start, the rest is the one arena,
 * and the heap does not grow. Otherwise CREATE_HEAP takes a chunk of `size`
 * bytes (a default when 0) from the default heap (malloc on hosted Linux),
 * holding the Heap struct and the first arena, and the heap grows by
 * further chunks of that size from there. DESTROY_HEAP gives every chunk
 * back at once, so the blocks need not be freed one by one. */

static void heap_lock(Heap *h) {
#if defined(OJAY_PLATFORM_LINUX_HOSTED)
  while (__atomic_exchange_n(&h->lock, 1, __ATOMIC_ACQUIRE)) {}
#else
  (void)h; /* bare metal: one core, so keeping the other threads out is enough */
  preempt_off();
#endif
}
static void heap_unlock(Heap *h) {
#if defined(OJAY_PLATFORM_LINUX_HOSTED)
  __atomic_store_n(&h->lock, 0, __ATOMIC_RELEASE);
#else
  (void)h;
  preempt_on();
#endif
}

void *memset(void *dst, int c, size_t n);

#define HEAP_STRUCT_SIZE(n) ((sizeof(Heap) + (n) * sizeof(HeapArena) + HEAP_ALIGN - 1) & ~(HEAP_ALIGN - 1))
#define HEAP_SEPARATE_ARENAS 24
#if defined(OJAY_PLATFORM_CORTEXM) || defined(OJAY_RISCV_BAREMETAL)
#define HEAP_DEFAULT_CHUNK 4096
#else
#define HEAP_DEFAULT_CHUNK 65536
#endif

static Heap *heap_create(void *region, int64_t size) {
  if (size < 0) return 0;
  Heap *h;
  uint8_t *start, *end;
  if (region) {
    uint8_t *r = (uint8_t *)region;
    uint8_t *base = (uint8_t *)(((uintptr_t)r + HEAP_ALIGN - 1) & ~(uintptr_t)(HEAP_ALIGN - 1));
    if ((uint64_t)size < (uint64_t)(base - r) + HEAP_STRUCT_SIZE(1) + 2 * HEAP_HDR + HEAP_MIN_BLOCK) return 0;
    h = (Heap *)base;
    memset(h, 0, HEAP_STRUCT_SIZE(1));
    h->max_arenas = 1;
    h->arenas = (HeapArena *)(base + sizeof(Heap));
    start = base + HEAP_STRUCT_SIZE(1);
    end = r + size;
  } else {
    size_t grow = size > 0 ? (size_t)size : HEAP_DEFAULT_CHUNK;
    if (grow > SIZE_MAX / 4) return 0;
    if (grow < 4 * HEAP_MIN_BLOCK) grow = 4 * HEAP_MIN_BLOCK;
    uint8_t *chunk = (uint8_t *)chunk_alloc(HEAP_STRUCT_SIZE(HEAP_SEPARATE_ARENAS) + grow);
    if (!chunk) return 0;
    h = (Heap *)chunk;
    memset(h, 0, HEAP_STRUCT_SIZE(HEAP_SEPARATE_ARENAS));
    h->max_arenas = HEAP_SEPARATE_ARENAS;
    h->arenas = (HeapArena *)(chunk + sizeof(Heap));
    h->grow = grow;
    h->self = chunk;
    start = chunk + HEAP_STRUCT_SIZE(HEAP_SEPARATE_ARENAS);
    end = start + grow;
  }
  if (!heap_arena_init(h, start, end, 0)) {
    if (h->self) chunk_free(h->self);
    return 0;
  }
  h->magic = HEAP_MAGIC;
  return h;
}

static void heap_destroy(Heap *h) {
  h->magic = 0;
  for (int i = 0; i < h->narenas; ++i)
    if (h->arenas[i].chunk) chunk_free(h->arenas[i].chunk);
  if (h->self) chunk_free(h->self);
}

enum { MODE_CREATE_HEAP = 7, MODE_DESTROY_HEAP = 8, MODE_IS_THIS_YOURS = 9, MODE_ALLOCATE_ALIGNED = 12 };

/* default_allocator_proc (src/preload.jai) for a separate heap (`heap` not
 * null), and for CREATE_HEAP / DESTROY_HEAP. */
void *__ojay_heap_call(int64_t mode, int64_t size, int64_t old_size, void *old_memory, void *heap) {
  if (mode == MODE_CREATE_HEAP) return heap_create(old_memory, size);
  if (!heap) return 0;
  Heap *h = (Heap *)heap;
  if (h->magic != HEAP_MAGIC) {
    Out o;
    out_init_fd(&o, 2);
    out_cstr(&o, "default_allocator_proc: ");
    out_hex(&o, (uint64_t)(uintptr_t)heap);
    out_cstr(&o, " is not a heap made with CREATE_HEAP (or it was destroyed).\n");
    out_flush(&o);
    plat_exit(1);
  }
  void *r = 0;
  heap_lock(h);
  switch (mode) {
    case MODE_ALLOCATE: r = heap_alloc(h, size); break;
    case MODE_ALLOCATE_ALIGNED: r = heap_alloc_aligned(h, size, old_size); break;
    case MODE_RESIZE: r = heap_realloc(h, old_memory, size); break;
    case MODE_FREE: heap_free(h, old_memory); break;
    case MODE_IS_THIS_YOURS:
      r = old_memory && heap_check_block(h, old_memory, heap_arena_of(h, old_memory)) ? (void *)1 : 0;
      break;
    case MODE_DESTROY_HEAP: heap_destroy(h); return 0;
    default: break;
  }
  heap_unlock(h);
  return r;
}

__attribute__((noreturn)) static void heap_out_of_memory(Heap *h, int64_t n) {
  Out o;
  out_init_fd(&o, 2);
  out_cstr(&o, "Out of memory: cannot allocate ");
  out_s64(&o, n);
  out_cstr(&o, " bytes");
#if defined(OJAY_OWN_HEAP)
  if (!h) h = &default_heap;
#endif
  if (h) {
    out_cstr(&o, HEAP_IS_DEFAULT(h) ? " (heap: " : h->grow ? " (separate heap: " : " (separate heap in a given region: ");
    out_u64(&o, h->total);
    out_cstr(&o, " bytes, ");
    out_u64(&o, h->free_bytes);
    out_cstr(&o, " free, largest free block ");
    out_u64(&o, heap_largest_free(h));
    out_cstr(&o, ")");
  }
  out_cstr(&o, ".\n");
  out_flush(&o);
  plat_exit(1);
}

__attribute__((noreturn)) static void heap_bad_pointer(const char *what, void *p) {
  Out o;
  out_init_fd(&o, 2);
  out_cstr(&o, what);
  out_cstr(&o, "(): ");
  out_hex(&o, (uint64_t)(uintptr_t)p);
  out_cstr(&o, " is not an allocated block (already freed, or not from the heap).\n");
  out_flush(&o);
  plat_exit(1);
}

/* Saved for get_command_line_arguments(). */
int __ojay_argc;
char **__ojay_argv;

/* get_command_line_arguments(): the arguments as Jai strings ({count, data}),
   built on the first call; the array and the strings belong to the runtime.
   Bare-metal programs have none. */
const OString *__ojay_command_line_arguments(int64_t *count) {
  static OString *args;
  static int64_t n;
  if (!args && __ojay_argc > 0 && __ojay_argv) {
    OString *a = (OString *)plat_alloc((int64_t)sizeof(OString) * __ojay_argc);
    if (a) {
      for (int i = 0; i < __ojay_argc; i++) {
        const char *s = __ojay_argv[i] ? __ojay_argv[i] : "";
        int64_t len = 0;
        while (s[len]) len++;
        a[i].count = len;
        a[i].data = (uint8_t *)s;
      }
      n = __ojay_argc;
      args = a;
    }
  }
  *count = n;
  return args;
}

/* Bare metal: the program's arguments from a semihosting SYS_GET_CMDLINE
 * string (the program name first), split at spaces; "double quotes" group
 * words (and "" is an empty argument). The buffers are static. */
#if (defined(OJAY_PLATFORM_CORTEXM) && !defined(OJAY_RTOS)) || defined(OJAY_RISCV_BAREMETAL)
#define OJAY_CMDLINE_MAX 512
#define OJAY_ARGS_MAX 32
static char cmdline_buf[OJAY_CMDLINE_MAX];
static char *cmdline_argv[OJAY_ARGS_MAX + 1];

static int split_cmdline(char *s, int64_t len, char ***argv_out) {
  int argc = 0;
  char *out = s; /* words are rewritten in place (quotes removed) */
  int64_t i = 0;
  while (i < len && argc < OJAY_ARGS_MAX) {
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
    if (i >= len) break;
    char *word = out;
    int quoted = 0;
    while (i < len && (quoted || !(s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))) {
      if (s[i] == '"') quoted = !quoted;
      else *out++ = s[i];
      i++;
    }
    if (i < len) i++; /* the separator (out never passes i, so the 0 below cannot overwrite unread text) */
    *out++ = 0;
    cmdline_argv[argc++] = word;
  }
  cmdline_argv[argc] = 0;
  *argv_out = cmdline_argv;
  return argc;
}
#endif

void __ojay_runtime_init(int argc, char **argv) {
#if defined(OJAY_RTOS)
  /* (The RTOS calls main without arguments.) */
  (void)argc;
  (void)argv;
#else
  __ojay_argc = argc;
  __ojay_argv = argv;
#endif
}

int64_t __ojay_print(const uint8_t *fmt, int64_t len, const OAny *args, int64_t n, int fd) {
  Out o;
  preempt_off();  /* (one print is not split up by other threads' output) */
  out_init_fd(&o, fd);
  format(&o, fmt, len, args, n);
  out_flush(&o);
  preempt_on();
  return o.total;
}

/* Allocates `size` bytes with `allocate` and `allocator`, or from the heap. */
static void *alloc_with(OAllocateFn allocate, const OAllocator *allocator, int64_t size) {
  return allocate ? allocate(MODE_ALLOCATE, size, 0, 0, allocator) : plat_alloc(size);
}

void __ojay_sprint(OString *result, const uint8_t *fmt, int64_t len, const OAny *args, int64_t n,
                   OAllocateFn allocate, const OAllocator *allocator) {
  Out o;
  out_init_heap(&o);
  format(&o, fmt, len, args, n);
  uint8_t *data = (uint8_t *)alloc_with(allocate, allocator, o.len + 1);
  for (int64_t i = 0; i < o.len; ++i) data[i] = o.buf[i];
  data[o.len] = 0;
  if (o.buf != o.local) plat_free(o.buf);
  result->count = o.len;
  result->data = data;
}

void __ojay_write_string(const uint8_t *data, int64_t len, int fd) {
  preempt_off();
  plat_write(fd, data, len);
  preempt_on();
}

/* Console input (the Console module): waits for input, then reads what is
 * there, up to len bytes. Returns the count, 0 at the end of the input, -1
 * when there is no console input (or an error). */
int64_t __ojay_read_input(uint8_t *data, int64_t len) { return len <= 0 ? 0 : plat_read(data, len); }

void *__ojay_alloc(int64_t size) { return plat_alloc(size); }
/* New / NewArray of a type aligned more than the heap guarantees (#align). */
void *__ojay_alloc_aligned(int64_t size, int64_t align) { return plat_alloc_aligned(size, align); }
void __ojay_free(void *p) { plat_free(p); }
void *__ojay_realloc(void *p, int64_t new_size, int64_t old_size) {
  (void)old_size;
  return plat_realloc(p, new_size);
}

__attribute__((noreturn)) void __ojay_exit(int code) { plat_exit(code); }

int __ojay_string_equal(const uint8_t *a, int64_t alen, const uint8_t *b, int64_t blen) {
  if (alen != blen) return 0;
  for (int64_t i = 0; i < alen; ++i)
    if (a[i] != b[i]) return 0;
  return 1;
}

/* `context_allocator` is the context's Allocator (with `allocate`), which the
 * array adopts when it first grows. */
// Makes room for `needed` items: exactly that many (array_reserve) or, when
// growing for array_add (`exact` = 0), at least twice as many as before.
/* `align`: 0, or the elements' alignment when it is more than the heap's
 * (#align); the array then moves to a new aligned block each time it grows,
 * from the heap or (with a context) from __allocate_aligned, the compiler's
 * aligned allocation through the array's allocator. */
typedef void *(*OAllocateAlignedFn)(int64_t size, int64_t align, const OAllocator *allocator);

void __ojay_array_reserve(ODynArray *a, int64_t elem_size, int64_t needed, int32_t exact, OAllocateFn allocate,
                          const OAllocator *context_allocator, int64_t align, OAllocateAlignedFn allocate_aligned) {
  if (a->allocated >= needed) return;
  // Items it does not own (a baked #run result: allocated 0) are copied into new memory.
  uint8_t *borrowed = a->allocated == 0 ? a->data : 0;
  if (borrowed) a->data = 0;
  int64_t cap = needed;
  if (!exact) {
    cap = a->allocated * 2;
    if (cap < 8) cap = 8;
    if (cap < needed) cap = needed;
  }
  uint8_t *data;
  if (allocate && !a->allocator.proc) a->allocator = *context_allocator;
  if (align > (int64_t)(2 * sizeof(void *))) {
    data = (uint8_t *)(allocate_aligned ? allocate_aligned(cap * elem_size, align, &a->allocator)
                                        : plat_alloc_aligned(cap * elem_size, align));
    if (data && a->data) {
      for (int64_t i = 0; i < a->count * elem_size; ++i) data[i] = a->data[i];
      if (allocate) allocate(MODE_FREE, 0, 0, a->data, &a->allocator);
      else plat_free(a->data);
    }
  } else if (allocate) {
    data = (uint8_t *)allocate(MODE_RESIZE, cap * elem_size, a->allocated * elem_size, a->data, &a->allocator);
  } else {
    data = (uint8_t *)plat_realloc(a->data, cap * elem_size);
  }
  if (!data) {
    static const char msg[] = "array_add / array_reserve: out of memory\n";
    plat_write(2, msg, sizeof(msg) - 1);
    plat_exit(1);
  }
  if (borrowed)
    for (int64_t i = 0; i < a->count * elem_size; ++i) data[i] = borrowed[i];
  a->data = data;
  a->allocated = cap;
}

uint8_t *__ojay_to_c_string(const uint8_t *data, int64_t len, OAllocateFn allocate, const OAllocator *allocator) {
  uint8_t *r = (uint8_t *)alloc_with(allocate, allocator, len + 1);
  for (int64_t i = 0; i < len; ++i) r[i] = data[i];
  r[len] = 0;
  return r;
}

__attribute__((noreturn)) void __ojay_bounds_fail(int64_t index, int64_t count, const uint8_t *file,
                                                  int64_t file_len, int line) {
  Out o;
  out_init_fd(&o, 2);
  out_bytes(&o, file, file_len);
  out_cstr(&o, ":");
  out_s64(&o, line);
  out_cstr(&o, ": Array bounds check failed. Index ");
  out_s64(&o, index);
  out_cstr(&o, ", count ");
  out_s64(&o, count);
  out_cstr(&o, ".\n");
  out_flush(&o);
  plat_exit(1);
}

__attribute__((noreturn)) void __ojay_assert_fail(const uint8_t *file, int64_t file_len, int line,
                                                  const uint8_t *msg, int64_t msg_len) {
  Out o;
  out_init_fd(&o, 2);
  out_bytes(&o, file, file_len);
  out_cstr(&o, ":");
  out_s64(&o, line);
  out_cstr(&o, ": Assertion failed");
  if (msg_len) {
    out_cstr(&o, ": ");
    out_bytes(&o, msg, msg_len);
  }
  out_cstr(&o, "\n");
  out_flush(&o);
  plat_exit(1);
}

/* ------------------------------------------------------------------------ */
/* Program startup and compiler support routines (no-libc platforms)        */

#if !defined(OJAY_PLATFORM_LINUX_HOSTED) && !defined(OJAY_RTOS)

int main(int argc, char **argv);

void *memcpy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
  return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  if (d < s) {
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
  } else {
    for (size_t i = n; i > 0; --i) d[i - 1] = s[i - 1];
  }
  return dst;
}

void *memset(void *dst, int c, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  for (size_t i = 0; i < n; ++i) d[i] = (uint8_t)c;
  return dst;
}

/* LLVM may turn a loop that looks for a zero byte (e.g. Basic's
   c_style_strlen) into a call of strlen. */
size_t strlen(const char *s) {
  size_t n = 0;
  while (s[n]) ++n;
  return n;
}

int memcmp(const void *a, const void *b, size_t n) {
  const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
  for (size_t i = 0; i < n; ++i)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

#endif

#if defined(OJAY_PLATFORM_LINUX_FREESTANDING)

__attribute__((noreturn, used)) void __ojay_start_c(long *sp) {
  int argc = (int)sp[0];
  char **argv = (char **)(sp + 1);
  plat_exit(main(argc, argv));
}

__asm__(
    ".text\n"
    ".global _start\n"
    ".type _start,@function\n"
    "_start:\n"
    "  xor %rbp, %rbp\n"
    "  mov %rsp, %rdi\n"
    "  and $-16, %rsp\n"
    "  call __ojay_start_c\n"
    "  hlt\n");

#elif defined(OJAY_PLATFORM_CORTEXM) && defined(OJAY_RTOS)

/* Under an RTOS the startup code, the vector table and the exception
 * handlers are the RTOS's (or the application's), and the C library has
 * memcpy and friends. The ARM EABI memory helpers that LLVM calls on
 * bare-metal targets are here in case the C library lacks them (newlib has
 * them; Zephyr's minimal libc does not): weak, over the C library's. */
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
__attribute__((weak)) void __aeabi_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
__attribute__((weak)) void __aeabi_memcpy4(void *d, const void *s, size_t n) { memcpy(d, s, n); }
__attribute__((weak)) void __aeabi_memcpy8(void *d, const void *s, size_t n) { memcpy(d, s, n); }
__attribute__((weak)) void __aeabi_memmove(void *d, const void *s, size_t n) { memmove(d, s, n); }
__attribute__((weak)) void __aeabi_memmove4(void *d, const void *s, size_t n) { memmove(d, s, n); }
__attribute__((weak)) void __aeabi_memmove8(void *d, const void *s, size_t n) { memmove(d, s, n); }
__attribute__((weak)) void __aeabi_memset(void *d, size_t n, int c) { memset(d, c, n); }
__attribute__((weak)) void __aeabi_memset4(void *d, size_t n, int c) { memset(d, c, n); }
__attribute__((weak)) void __aeabi_memset8(void *d, size_t n, int c) { memset(d, c, n); }
__attribute__((weak)) void __aeabi_memclr(void *d, size_t n) { memset(d, 0, n); }
__attribute__((weak)) void __aeabi_memclr4(void *d, size_t n) { memset(d, 0, n); }
__attribute__((weak)) void __aeabi_memclr8(void *d, size_t n) { memset(d, 0, n); }

#elif defined(OJAY_PLATFORM_CORTEXM)

/* The ARM EABI memory helpers LLVM uses on bare-metal targets. */
void __aeabi_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy4(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy8(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memmove(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove4(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove8(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memset(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset4(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset8(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memclr(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr4(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr8(void *d, size_t n) { memset(d, 0, n); }

/* Symbols provided by the board linker script. */
extern uint8_t __stack_top[];
extern uint8_t __data_load[], __data_start[], __data_end[];
extern uint8_t __bss_start[], __bss_end[];

#define SCB_CPACR (*(volatile uint32_t *)0xE000ED88u)
#define SCB_CFSR (*(volatile uint32_t *)0xE000ED28u)
#define SCB_HFSR (*(volatile uint32_t *)0xE000ED2Cu)
#define SCB_CCR (*(volatile uint32_t *)0xE000ED14u)
#define SCB_VTOR (*(volatile uint32_t *)0xE000ED08u)
#define CFSR_STKOF (1u << 20) /* UsageFault: stack limit (MSPLIM) violated */

/* Defined by the MCX N947 board scripts. */
extern uint8_t __ojay_board_mcxn947 __attribute__((weak));

/* The reset vector. On the MCX N947 the SRAM's ECC is on after reset
 * (SYSCON ECC_ENABLE_CTRL), and then part of the 256 KB holds the ECC bits of
 * the rest: a program that uses all of it sees writes to one place change
 * another. NXP's startup code turns it off, and so does this, before anything
 * touches RAM (the C code after it pushes onto the stack). r0 / r1 are passed
 * on unchanged. */
__asm__(
    ".section .text.Reset_Handler, \"ax\", %progbits\n"
    ".global Reset_Handler\n"
    ".type Reset_Handler, %function\n"
    ".thumb_func\n"
    ".weak __ojay_board_mcxn947\n"
    "Reset_Handler:\n"
    "  ldr r2, =__ojay_board_mcxn947\n"
    "  cbz r2, 1f\n"
    "  ldr r2, =0x40000E44\n"            /* SYSCON ECC_ENABLE_CTRL */
    "  movs r3, #0\n"
    "  str r3, [r2]\n"
    "  dsb\n"
    "  isb\n"
    "1:\n"
    "  b __ojay_reset\n"
    ".ltorg\n");
void Reset_Handler(void);

typedef void (*Vector)(void);
#define OJAY_VECTORS (16 + MCX_LP_FLEXCOMM4_IRQ + 1)
extern const Vector __ojay_vectors[OJAY_VECTORS];

/* r0 / r1 hold whatever the core had at reset, or the values a debugger set
 * to announce that it handles semihosting (see "Console"). */
__attribute__((noreturn, used)) void __ojay_reset(uint32_t r0, uint32_t r1) {
  int announced = r0 == OJAY_DEBUGGER_MAGIC && r1 == ~OJAY_DEBUGGER_MAGIC;
  /* Enable the FPU (CP10/CP11 full access) before any floating-point code. */
  SCB_CPACR |= 0xFu << 20;
  __asm__ volatile("dsb\n isb" ::: "memory");
  /* A stack overflow faults (ARMv8-M stack limit) instead of overwriting the
   * heap: the main stack ends at __heap_end (the Thread module switches the
   * limit with each thread's stack). The fault handlers ignore the limit
   * (CCR.STKOFHFNMIGN), so they can still report it. */
  SCB_CCR |= 1u << 10;
  __asm__ volatile("msr msplim, %0" : : "r"(__heap_end));
  /* The runtime's vector table (a debugger or bootloader may have left VTOR elsewhere). */
  SCB_VTOR = (uint32_t)(uintptr_t)__ojay_vectors;
  if ((uintptr_t)__data_start != (uintptr_t)__data_load) {
    for (uint8_t *d = __data_start, *s = __data_load; d < __data_end;) *d++ = *s++;
  }
  for (uint8_t *d = __bss_start; d < __bss_end;) *d++ = 0;
  debugger_announced = announced;
  /* Drive the console's TX line from the start when it will carry the output. */
  if (!semihost_available() && !__ojay_console_write && have_uart()) uart_init();
  int argc = 0;
  char **argv = 0;
  if (semihost_available()) {  /* the arguments the debugger (or simulator) was given */
    uintptr_t args[2] = {(uintptr_t)cmdline_buf, OJAY_CMDLINE_MAX - 1};
    if (semihost(SH_GET_CMDLINE, args) == 0 && args[1] < OJAY_CMDLINE_MAX)
      argc = split_cmdline(cmdline_buf, (int64_t)args[1], &argv);
  }
  plat_exit(main(argc, argv));
}

static void fault(const char *what) {
  if (SCB_CFSR & CFSR_STKOF)
    what = "stack overflow (a thread's stack_size or the board script's STACK_SIZE is too small)";
  Out o;
  out_init_fd(&o, 2);
  out_cstr(&o, "\n*** ");
  out_cstr(&o, what);
  out_cstr(&o, " (CFSR=");
  out_hex(&o, SCB_CFSR);
  out_cstr(&o, " HFSR=");
  out_hex(&o, SCB_HFSR);
  out_cstr(&o, ")\n");
  out_flush(&o);
  plat_exit(134);
}

__attribute__((noreturn, used)) void __ojay_fault_nmi(void) { fault("NMI"); for (;;) {} }
__attribute__((noreturn, used)) void __ojay_fault_hard(void) { fault("HardFault"); for (;;) {} }
__attribute__((noreturn, used)) void __ojay_fault_memmanage(void) { fault("MemManage fault"); for (;;) {} }
__attribute__((noreturn, used)) void __ojay_fault_bus(void) { fault("BusFault"); for (;;) {} }
__attribute__((noreturn, used)) void __ojay_fault_usage(void) { fault("UsageFault"); for (;;) {} }
__attribute__((noreturn, used)) void __ojay_fault_secure(void) { fault("SecureFault"); for (;;) {} }
__attribute__((noreturn, used)) void __ojay_fault_default(void) { fault("unexpected interrupt"); for (;;) {} }

/* The handlers report the fault and exit, never returning, so they first
 * move to the top of the main stack with no stack limit: the stack they were
 * entered on may be the one that overflowed (a thread's, at its limit), and
 * printing the report there would write below it, over the heap or .bss. */
#define FAULT_ENTRY(name, target)                                   \
  ".section .text." #name ", \"ax\", %progbits\n"                   \
  ".global " #name "\n"                                             \
  ".type " #name ", %function\n"                                    \
  ".thumb_func\n" #name ":\n"                                       \
  "  movs r0, #0\n"                                                 \
  "  msr msplim, r0\n"                                              \
  "  ldr r0, =__stack_top\n"                                        \
  "  mov sp, r0\n"                                                  \
  "  b " #target "\n"                                               \
  ".ltorg\n"
__asm__(FAULT_ENTRY(NMI_Handler, __ojay_fault_nmi) FAULT_ENTRY(HardFault_Handler, __ojay_fault_hard)
        FAULT_ENTRY(MemManage_Handler, __ojay_fault_memmanage) FAULT_ENTRY(BusFault_Handler, __ojay_fault_bus)
        FAULT_ENTRY(UsageFault_Handler, __ojay_fault_usage) FAULT_ENTRY(SecureFault_Handler, __ojay_fault_secure)
        FAULT_ENTRY(Default_Handler, __ojay_fault_default));
void NMI_Handler(void);
void HardFault_Handler(void);
void MemManage_Handler(void);
void BusFault_Handler(void);
void UsageFault_Handler(void);
void SecureFault_Handler(void);
void Default_Handler(void);
void PendSV_Handler(void);
void SysTick_Handler(void);


/* The vector table: the core exceptions, then the device interrupts up to
 * the last one the runtime uses: the UART consoles' receive interrupts, the
 * MPS2 AN505's UART0 RX (IRQ 32) and the MCX N947's LP_FLEXCOMM4 (IRQ 39),
 * each enabled only on its board. The others are never enabled by the
 * runtime. */
__attribute__((section(".vectors"), used)) const Vector __ojay_vectors[OJAY_VECTORS] = {
    (Vector)(uintptr_t)__stack_top,
    (Vector)Reset_Handler,
    (Vector)NMI_Handler,
    (Vector)HardFault_Handler,
    (Vector)MemManage_Handler,
    (Vector)BusFault_Handler,
    (Vector)UsageFault_Handler,
    (Vector)SecureFault_Handler,
    0, 0, 0,                 /* reserved */
    (Vector)Default_Handler, /* SVCall */
    (Vector)Default_Handler, /* DebugMonitor */
    0,                       /* reserved */
    (Vector)PendSV_Handler,  /* (the Thread module's switches) */
    (Vector)SysTick_Handler, /* (the clock) */
    [16 ... 16 + MPS2_UART0_RX_IRQ - 1] = (Vector)Default_Handler,
    [16 + MPS2_UART0_RX_IRQ] = (Vector)__ojay_mps2_uart_irq,
    [16 + MPS2_UART0_RX_IRQ + 1 ... 16 + MCX_LP_FLEXCOMM4_IRQ - 1] = (Vector)Default_Handler,
    [16 + MCX_LP_FLEXCOMM4_IRQ] = (Vector)__ojay_mcx_uart_irq,
};

#elif defined(OJAY_RISCV_BAREMETAL)

extern uint8_t __data_load[], __data_start[], __data_end[];
extern uint8_t __bss_start[], __bss_end[];

#if defined(OJAY_PLATFORM_ESP32C6)
/* Application descriptor (ESP-IDF's esp_app_desc_t, 256 bytes). The ESP-IDF
 * second-stage bootloader refuses to boot an application image whose first
 * segment does not start with it; the linker script places it first. Zero
 * eFuse revision limits mean "no limit"; an MMU page size of 0 means the
 * default. */
typedef struct {
  uint32_t magic_word;
  uint32_t secure_version;
  uint32_t reserv1[2];
  char version[32];
  char project_name[32];
  char time[16];
  char date[16];
  char idf_ver[32];
  uint8_t app_elf_sha256[32];
  uint16_t min_efuse_blk_rev_full;
  uint16_t max_efuse_blk_rev_full;
  uint8_t mmu_page_size;
  uint8_t spi_flash_mode;
  uint8_t reserv3[2];
  uint32_t reserv2[18];
} EspAppDesc;
_Static_assert(sizeof(EspAppDesc) == 256, "esp_app_desc_t must be 256 bytes");

__attribute__((section(".ojay.image_header"), used)) const EspAppDesc __ojay_esp_app_desc = {
    .magic_word = 0xABCD5432u,
    .version = "1",
    .project_name = "ojay",
    .idf_ver = "ojay runtime",
};

/* Espressif's newlib reaches its per-thread state (errno, used by libm)
 * through __getreent(); a single-threaded program needs only one. errno is
 * the first member, and the area is generously sized. */
static uint64_t g_reent[128];
void *__getreent(void) { return g_reent; }

#define REG(addr) (*(volatile uint32_t *)(addr))
#define WDT_WKEY 0x50D83AA1u

/* The ROM and the second-stage bootloader leave watchdogs running; a bare
 * program has to stop them (or it is reset after a few seconds). */
static void disable_watchdogs(void) {
  static const uint32_t timg[2] = {0x60008000u, 0x60009000u};
  for (int i = 0; i < 2; ++i) {
    REG(timg[i] + 0x64) = WDT_WKEY;   /* TIMG_WDTWPROTECT */
    REG(timg[i] + 0x48) = 1u << 22;   /* TIMG_WDTCONFIG0: disabled, WDT_CONF_UPDATE_EN */
    REG(timg[i] + 0x64) = 0;
  }
  REG(0x600B1C18u) = WDT_WKEY;        /* LP_WDT_WPROTECT */
  REG(0x600B1C00u) = 0;               /* LP_WDT_CONFIG0: RTC watchdog off */
  REG(0x600B1C18u) = 0;
  REG(0x600B1C20u) = WDT_WKEY;        /* LP_WDT_SWD_WPROTECT */
  REG(0x600B1C1Cu) |= 1u << 18;       /* LP_WDT_SWD_CONFIG: super watchdog auto-feed */
  REG(0x600B1C20u) = 0;
}
#endif

__attribute__((noreturn, used)) void __ojay_reset(void) {
#if defined(OJAY_PLATFORM_ESP32C6)
  disable_watchdogs();
#endif
  if ((uintptr_t)__data_start != (uintptr_t)__data_load) {
    for (uint8_t *d = __data_start, *s = __data_load; d < __data_end;) *d++ = *s++;
  }
  for (uint8_t *d = __bss_start; d < __bss_end;) *d++ = 0;
  int argc = 0;
  char **argv = 0;
  {  /* the arguments the debugger was given (skipped without one: see __ojay_semihost_dead) */
    uintptr_t args[2] = {(uintptr_t)cmdline_buf, OJAY_CMDLINE_MAX - 1};
    int r = semihost(SH_GET_CMDLINE, args);
    if (!__ojay_semihost_dead && r == 0 && args[1] < OJAY_CMDLINE_MAX)
      argc = split_cmdline(cmdline_buf, (int64_t)args[1], &argv);
  }
  plat_exit(main(argc, argv));
}

static uint32_t read_csr_mcause(void) { uint32_t v; __asm__ volatile("csrr %0, mcause" : "=r"(v)); return v; }
static uint32_t read_csr_mepc(void) { uint32_t v; __asm__ volatile("csrr %0, mepc" : "=r"(v)); return v; }
static uint32_t read_csr_mtval(void) { uint32_t v; __asm__ volatile("csrr %0, mtval" : "=r"(v)); return v; }

__attribute__((noreturn, used)) void __ojay_fault(void) {
  uint32_t cause = read_csr_mcause(), epc = read_csr_mepc(), tval = read_csr_mtval();
  Out o;
  out_init_fd(&o, 2);
  out_cstr(&o, "\n*** exception (mcause=");
  out_hex(&o, cause);
  out_cstr(&o, " mepc=");
  out_hex(&o, epc);
  out_cstr(&o, " mtval=");
  out_hex(&o, tval);
  out_cstr(&o, ")\n");
  out_flush(&o);
  plat_exit(134);
}

/* With an FPU (ilp32f / ilp32d): mstatus.FS = Initial turns it on, and the
 * rounding mode and flags start cleared. */
#if defined(__riscv_flen)
#define START_FPU "  li t0, 0x2000\n  csrs mstatus, t0\n  csrw fcsr, zero\n"
#else
#define START_FPU ""
#endif

/* Entry point (from a debugger, or from the ESP-IDF second-stage bootloader).
 * The trap vector is used in vectored mode: entry 0 takes the exceptions,
 * entry n interrupt n. Interrupts stay disabled until the Thread module
 * starts threads, and then only the timer's is enabled (with time slicing).
 * A breakpoint exception means a semihosting call was made with no debugger
 * attached: it is skipped and console output switches to the USB
 * Serial/JTAG port (ESP32-C6) or the program's __ojay_console_write. An
 * ecall is the Thread module's yield: it and the interrupts go to
 * __ojay_switch_trap. */
__asm__(
    ".section .text._start, \"ax\", @progbits\n"
    ".global _start\n"
    ".type _start, @function\n"
    "_start:\n"
    "  csrci mstatus, 8\n"
    START_FPU
    "  la sp, __stack_top\n"
    "  la t0, __ojay_trap_vector\n"
    "  ori t0, t0, 1\n"
    "  csrw mtvec, t0\n"
    "  j __ojay_reset\n"
    "\n"
    ".section .text.__ojay_trap_vector, \"ax\", @progbits\n"
    ".balign 256\n"
    ".global __ojay_trap_vector\n"
    "__ojay_trap_vector:\n"
    ".option push\n"
    ".option norvc\n"                /* (4-byte entries) */
    "  j __ojay_exception\n"
    ".rept 31\n"
    "  j __ojay_switch_trap\n"
    ".endr\n"
    ".option pop\n"
    "__ojay_exception:\n"
    "  csrw mscratch, t0\n"
    "  csrr t0, mcause\n"
    "  addi t0, t0, -3\n"            /* breakpoint? */
    "  bnez t0, 1f\n"
    "  csrr t0, mepc\n"
    "  addi t0, t0, 4\n"             /* skip the (uncompressed) ebreak */
    "  csrw mepc, t0\n"
    "  la t0, __ojay_semihost_dead\n"
    "  sw sp, 0(t0)\n"               /* any non-zero value */
    "  csrr t0, mscratch\n"
    "  mret\n"
    "1:\n"
    "  addi t0, t0, -8\n"            /* ecall from machine mode (11)? */
    "  bnez t0, 2f\n"
    "  csrr t0, mscratch\n"
    "  j __ojay_switch_trap\n"
    "2:\n"
    "  j __ojay_fault\n");

#endif

/* ------------------------------------------------------------------------ */
/* Semihosting for the modules (the File module on bare metal): op and its    */
/* argument block as the semihosting spec gives them. Returns -1 (what the    */
/* calls return on failure) when no debugger handles semihosting.             */

#if defined(OJAY_PLATFORM_CORTEXM)
int32_t __ojay_semihost_call(int32_t op, void *args) {
  if (!semihost_available()) return -1;
  return semihost(op, args);
}
#elif defined(OJAY_RISCV_BAREMETAL)
int32_t __ojay_semihost_call(int32_t op, void *args) {
  if (__ojay_semihost_dead) return -1;
  int r = semihost(op, args);
  return __ojay_semihost_dead ? -1 : r;
}
#endif

/* ------------------------------------------------------------------------ */
/* Atomics and cooperative tasks (the Thread module)                         */
/*                                                                           */
/* Atomics for the Thread module (atomic_add, atomic_swap, compare_and_swap */
/* on 1-, 2-, 4- and 8-byte values). Up to 32 bits every target has the     */
/* instructions (x86 lock prefix, Arm LDREX/STREX, RISC-V LR/SC and AMOs);   */
/* the 32-bit microcontrollers have no 64-bit exclusive access, so there the */
/* 64-bit update is done with interrupts masked (they are single core).      */

#if defined(OJAY_PLATFORM_CORTEXM)
static inline uint32_t irq_save(void) {
  uint32_t m;
  __asm__ volatile("mrs %0, primask\n cpsid i" : "=r"(m) : : "memory");
  return m;
}
static inline void irq_restore(uint32_t m) { __asm__ volatile("msr primask, %0" : : "r"(m) : "memory"); }
#elif defined(OJAY_RISCV_BAREMETAL)
static inline uint32_t irq_save(void) {
  uint32_t m;
  __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(m) : : "memory");
  return m;
}
static inline void irq_restore(uint32_t m) { __asm__ volatile("csrs mstatus, %0" : : "r"(m & 8) : "memory"); }
#endif

#define OJAY_ATOMICS(BITS, T)                                                         \
  T __ojay_atomic_add##BITS(T *p, T delta) {                                          \
    return __atomic_fetch_add(p, delta, __ATOMIC_SEQ_CST);                            \
  }                                                                                   \
  T __ojay_atomic_swap##BITS(T *p, T value) {                                         \
    return __atomic_exchange_n(p, value, __ATOMIC_SEQ_CST);                           \
  }                                                                                   \
  T __ojay_atomic_cas##BITS(T *p, T expected, T desired) {                            \
    __atomic_compare_exchange_n(p, &expected, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
    return expected; /* the old value */                                              \
  }
OJAY_ATOMICS(8, uint8_t)
OJAY_ATOMICS(16, uint16_t)
OJAY_ATOMICS(32, uint32_t)

#if defined(OJAY_PLATFORM_CORTEXM) || defined(OJAY_RISCV_BAREMETAL)
int64_t __ojay_atomic_add64(int64_t *p, int64_t delta) {
  uint32_t m = irq_save();
  int64_t old = *(volatile int64_t *)p;
  *(volatile int64_t *)p = (int64_t)((uint64_t)old + (uint64_t)delta);
  irq_restore(m);
  return old;
}
int64_t __ojay_atomic_swap64(int64_t *p, int64_t value) {
  uint32_t m = irq_save();
  int64_t old = *(volatile int64_t *)p;
  *(volatile int64_t *)p = value;
  irq_restore(m);
  return old;
}
int64_t __ojay_atomic_cas64(int64_t *p, int64_t expected, int64_t desired) {
  uint32_t m = irq_save();
  int64_t old = *(volatile int64_t *)p;
  if (old == expected) *(volatile int64_t *)p = desired;
  irq_restore(m);
  return old;
}
#else
OJAY_ATOMICS(64, int64_t)
#endif

/* Threads (bare metal): the clock, and switching between threads. The
 * Thread module keeps the run ring (in Jai) and gives the runtime its
 * switch hook: hook(sp, &limit) is called with the saved stack pointer of the
 * running thread and returns the one of the thread to run next (and the
 * lowest address its stack may reach; null: the main stack's).
 *
 * Every switch is made by an exception, so every thread that is not running
 * has the same frame on its stack: a yield pends one (PendSV on Cortex-M,
 * ecall on RISC-V), and with time slicing on (__ojay_set_time_slice) the
 * timer interrupt does when a slice is over, unless the preemption lock is
 * held: then the switch waits for preempt_on. The frame holds all the
 * registers the interrupted code may use and the current context pointer
 * (the compiler's __ojay_context, external in a program that imports Thread).
 *
 * The clock (__ojay_clock_ms, for the waits' timeouts) is SysTick at 1 kHz on
 * Cortex-M (the core clock: the board script's __ojay_core_clock_hz, else 48
 * MHz), SYSTIMER unit 0 (16 MHz) on the ESP32-C6, and the CLINT's mtime (10
 * MHz, QEMU virt) on the other RISC-V targets. It starts when first read. */
#if defined(OJAY_RTOS)

/* Under an RTOS the Thread module's threads are RTOS tasks (it calls the
 * glue), and the clock is the RTOS's. */
uint64_t __ojay_clock_ms(void) { return __ojay_rtos_clock_ms(); }

#elif defined(OJAY_PLATFORM_CORTEXM) || defined(OJAY_RISCV_BAREMETAL)

extern void *__ojay_context __attribute__((weak));
typedef void *(*SwitchHook)(void *sp, void **limit);
static SwitchHook switch_hook;
static volatile uint32_t slice_ms;  /* the time slice (ms); 0: none (cooperative) */

__attribute__((noreturn, used)) void __ojay_task_returned(void) {
  static const char msg[] = "\n*** a task's entry procedure returned\n";
  plat_write(2, msg, sizeof msg - 1);
  plat_exit(134);
}

#if defined(OJAY_PLATFORM_CORTEXM)

#define SCB_ICSR MMIO(0xE000ED04u)
#define SCB_SHPR3 MMIO(0xE000ED20u)
#define SYST_CSR MMIO(0xE000E010u)
#define SYST_RVR MMIO(0xE000E014u)
#define SYST_CVR MMIO(0xE000E018u)
#define ICSR_PENDSVSET (1u << 28)
extern char __ojay_core_clock_hz[] __attribute__((weak));

static volatile uint32_t clock_lo, clock_hi;  /* milliseconds since the clock started */
static volatile uint32_t slice_left;          /* of the running thread's slice */
static int clock_running;

static void clock_start(void) {
  if (clock_running) return;
  clock_running = 1;
  uint32_t hz = &__ojay_core_clock_hz ? (uint32_t)(uintptr_t)__ojay_core_clock_hz : 48000000u;
  SCB_SHPR3 |= 0xFFFF0000u;  /* PendSV and SysTick: the lowest priority */
  SYST_RVR = hz / 1000u - 1u;
  SYST_CVR = 0;
  SYST_CSR = 7u;  /* the core clock, interrupt, enabled */
}

uint64_t __ojay_clock_ms(void) {
  clock_start();
  uint32_t hi, lo;
  do {
    hi = clock_hi;
    lo = clock_lo;
  } while (hi != clock_hi);
  return (uint64_t)hi << 32 | lo;
}

void __ojay_systick(void) {
  uint32_t lo = clock_lo + 1u;
  clock_lo = lo;
  if (lo == 0) clock_hi = clock_hi + 1u;
  if (slice_ms && switch_hook && --slice_left == 0) {
    slice_left = slice_ms;
    if (__ojay_preempt_lock) __ojay_preempt_pending = 1;
    else SCB_ICSR = ICSR_PENDSVSET;
  }
}

void __ojay_task_yield(void) {
  if (!switch_hook) return;
  SCB_ICSR = ICSR_PENDSVSET;
  __asm__ volatile("dsb\n isb" ::: "memory");
}

void __ojay_threads_start(SwitchHook hook) {
  SCB_SHPR3 |= 0x00FF0000u;  /* PendSV: the lowest priority (it runs when no other handler does) */
  switch_hook = hook;
}

void __ojay_set_time_slice(uint32_t ms) {
  clock_start();
  slice_left = ms;
  slice_ms = ms;
}

/* PendSV: saves the running thread's frame on its stack, asks the hook for
 * the next thread and returns into it. The frame, from the saved stack
 * pointer up: the context pointer, r4-r11, EXC_RETURN, [s16-s31 when the
 * exception frame has the FP part], then what the exception stacked (r0-r3,
 * r12, lr, pc, xPSR, [s0-s15, FPSCR]). A new thread's frame has EXC_RETURN
 * 0: it returns like the switch that first runs it, with a basic frame. */
uint32_t __ojay_pendsv_exc_return;  /* (the asm's) */
void *__ojay_pendsv_limit;
void *__ojay_pendsv_switch(void *sp) {
  void *limit = 0;
  void *next = switch_hook(sp, &limit);
  slice_left = slice_ms;  /* (a full slice for the next thread) */
  __ojay_pendsv_limit = limit ? limit : (void *)__heap_end;
  return next;
}

#if defined(__ARM_FP)
#define PENDSV_FP_SAVE "  tst lr, #0x10\n  it eq\n  vpusheq {s16-s31}\n"
#define PENDSV_FP_RESTORE "  tst lr, #0x10\n  it eq\n  vpopeq {s16-s31}\n"
#else
#define PENDSV_FP_SAVE ""
#define PENDSV_FP_RESTORE ""
#endif
__asm__(
    ".weak __ojay_context\n"             /* (defined in programs that import Thread) */
    ".section .text.PendSV_Handler, \"ax\", %progbits\n"
    ".global PendSV_Handler\n"
    ".type PendSV_Handler, %function\n"
    ".thumb_func\n"
    "PendSV_Handler:\n"
    PENDSV_FP_SAVE
    "  push {r4-r11, lr}\n"
    "  ldr r1, =__ojay_pendsv_exc_return\n"
    "  orr r0, lr, #0x10\n"            /* (a basic frame: for new threads) */
    "  str r0, [r1]\n"
    "  movs r0, #0\n"
    "  ldr r1, =__ojay_context\n"
    "  cbz r1, 1f\n"
    "  ldr r0, [r1]\n"
    "1:\n"
    "  push {r0}\n"                    /* (10 words in all: sp stays 8-byte aligned) */
    "  mov r0, sp\n"
    "  bl __ojay_pendsv_switch\n"
    "  movs r1, #0\n"
    "  msr msplim, r1\n"               /* (no limit while sp moves to the other stack) */
    "  mov sp, r0\n"
    "  ldr r1, =__ojay_pendsv_limit\n"
    "  ldr r1, [r1]\n"
    "  msr msplim, r1\n"
    "  pop {r0}\n"
    "  ldr r1, =__ojay_context\n"
    "  cbz r1, 2f\n"
    "  str r0, [r1]\n"
    "2:\n"
    "  pop {r4-r11, lr}\n"
    "  cmp lr, #0\n"
    "  bne 3f\n"
    "  ldr lr, =__ojay_pendsv_exc_return\n"
    "  ldr lr, [lr]\n"
    "3:\n"
    PENDSV_FP_RESTORE
    "  bx lr\n"
    ".ltorg\n"
    "\n"
    ".section .text.SysTick_Handler, \"ax\", %progbits\n"
    ".global SysTick_Handler\n"
    ".type SysTick_Handler, %function\n"
    ".thumb_func\n"
    "SysTick_Handler:\n"
    "  b __ojay_systick\n");

/* A new thread's first frame below stack_top: returning into it calls
 * entry(arg) (which must never return). */
void *__ojay_task_stack_init(void *stack_top, void (*entry)(void *), void *arg) {
  enum { WORDS = 1 + 9 + 8 };  /* ctx, r4-r11 + EXC_RETURN, the exception frame */
  uint32_t *sp = (uint32_t *)((uintptr_t)stack_top & ~(uintptr_t)7);
  sp -= WORDS;
  for (int i = 0; i < WORDS; ++i) sp[i] = 0;
  uint32_t *frame = sp + 10;
  frame[0] = (uint32_t)(uintptr_t)arg;                          /* r0 */
  frame[5] = (uint32_t)(uintptr_t)__ojay_task_returned | 1u;    /* lr */
  frame[6] = (uint32_t)(uintptr_t)entry & ~1u;                  /* pc */
  frame[7] = 0x01000000u;                                       /* xPSR: Thumb */
  return sp;
}

#else /* RISC-V (RV32) */

#ifndef MMIO
#define MMIO(a) (*(volatile uint32_t *)(uintptr_t)(a))
#endif

/* ---- the timer */
#if defined(OJAY_PLATFORM_ESP32C6)
#define SYSTIMER 0x6000A000u
#define SYSTIMER_CONF (SYSTIMER + 0x0u)
#define SYSTIMER_UNIT0_OP (SYSTIMER + 0x4u)
#define SYSTIMER_TARGET0_CONF (SYSTIMER + 0x34u)
#define SYSTIMER_UNIT0_VALUE_HI (SYSTIMER + 0x40u)
#define SYSTIMER_UNIT0_VALUE_LO (SYSTIMER + 0x44u)
#define SYSTIMER_COMP0_LOAD (SYSTIMER + 0x50u)
#define SYSTIMER_INT_ENA (SYSTIMER + 0x64u)
#define SYSTIMER_INT_CLR (SYSTIMER + 0x6Cu)
#define INTMTX_SYSTIMER_TARGET0_MAP 0x600100E4u /* interrupt source 57 */
/* The CPU's interrupt controller (INTPRI; on this chip the timer's line is
 * taken only when it is enabled there and in mie). */
#define INTPRI 0x600C5000u
#define INTPRI_ENABLE (INTPRI + 0x0u)
#define INTPRI_TYPE (INTPRI + 0x4u)
#define INTPRI_PRI(n) (INTPRI + 0xCu + 4u * (n))
#define INTPRI_THRESH (INTPRI + 0x8Cu)
#define TIMER_LINE 9u  /* the CPU interrupt the timer is routed to (one ESP-IDF leaves free) */
#define TICKS_PER_MS 16000u
static uint64_t timer_now(void) {
  MMIO(SYSTIMER_UNIT0_OP) = 1u << 30;  /* UPDATE */
  while (!(MMIO(SYSTIMER_UNIT0_OP) & (1u << 29))) {}  /* VALUE_VALID */
  return (uint64_t)(MMIO(SYSTIMER_UNIT0_VALUE_HI) & 0xFFFFFu) << 32 | MMIO(SYSTIMER_UNIT0_VALUE_LO);
}
static void timer_slices(uint32_t ms) {
  __asm__ volatile("csrc mie, %0" : : "r"(1u << TIMER_LINE));
  MMIO(SYSTIMER_INT_ENA) &= ~1u;
  MMIO(SYSTIMER_CONF) &= ~(1u << 24);  /* TARGET0_WORK_EN */
  if (!ms) return;
  MMIO(SYSTIMER_TARGET0_CONF) = 1u << 30 | (ms * TICKS_PER_MS);  /* period mode, unit 0 */
  MMIO(SYSTIMER_COMP0_LOAD) = 1u;
  MMIO(SYSTIMER_CONF) |= 1u << 24;
  MMIO(SYSTIMER_INT_CLR) = 1u;
  MMIO(SYSTIMER_INT_ENA) |= 1u;
  MMIO(INTMTX_SYSTIMER_TARGET0_MAP) = TIMER_LINE;
  MMIO(INTPRI_TYPE) &= ~(1u << TIMER_LINE);  /* level */
  MMIO(INTPRI_PRI(TIMER_LINE)) = 3u;
  MMIO(INTPRI_THRESH) = 1u;
  MMIO(INTPRI_ENABLE) |= 1u << TIMER_LINE;
  __asm__ volatile("csrs mie, %0" : : "r"(1u << TIMER_LINE));  /* (the line is enabled in mie too) */
}
static int timer_interrupt(uint32_t cause) {
  if (cause != TIMER_LINE) return 0;
  MMIO(SYSTIMER_INT_CLR) = 1u;
  return 1;
}
static void interrupts_init(void) {  /* (none but the timer's, when on) */
  MMIO(INTPRI_ENABLE) = 0;
  __asm__ volatile("csrw mie, zero");
}
#else
/* The CLINT of QEMU's virt machine (hart 0). */
#define CLINT_MTIMECMP 0x02004000u
#define CLINT_MTIME 0x0200BFF8u
#define TICKS_PER_MS 10000u
static uint32_t slice_ticks;
static uint64_t timer_now(void) {
  uint32_t hi, lo;
  do {
    hi = MMIO(CLINT_MTIME + 4u);
    lo = MMIO(CLINT_MTIME);
  } while (hi != MMIO(CLINT_MTIME + 4u));
  return (uint64_t)hi << 32 | lo;
}
static void timer_compare(uint64_t at) {
  MMIO(CLINT_MTIMECMP + 4u) = 0xFFFFFFFFu;  /* (no early match while the halves change) */
  MMIO(CLINT_MTIMECMP) = (uint32_t)at;
  MMIO(CLINT_MTIMECMP + 4u) = (uint32_t)(at >> 32);
}
static void timer_slices(uint32_t ms) {
  __asm__ volatile("csrc mie, %0" : : "r"(1u << 7));  /* MTIE */
  slice_ticks = ms * TICKS_PER_MS;
  if (!ms) return;
  timer_compare(timer_now() + slice_ticks);
  __asm__ volatile("csrs mie, %0" : : "r"(1u << 7));
}
static int timer_interrupt(uint32_t cause) {
  if (cause != 7u) return 0;  /* machine timer */
  timer_compare(timer_now() + slice_ticks);
  return 1;
}
static void interrupts_init(void) { __asm__ volatile("csrw mie, zero"); }
#endif

static uint64_t clock_base;
static int clock_running;
uint64_t __ojay_clock_ms(void) {
  if (!clock_running) {
    clock_running = 1;
    clock_base = timer_now();
  }
  return (timer_now() - clock_base) / TICKS_PER_MS;
}

void __ojay_task_yield(void) {
  if (switch_hook) __asm__ volatile("ecall" ::: "memory");
}

/* Before the first interrupt is enabled: none is (a bootloader may have left
 * some on), then interrupts on in mstatus: only the timer's is ever enabled. */
static void interrupts_start(void) {
  static int started;
  if (started) return;
  started = 1;
  interrupts_init();
  __asm__ volatile("csrsi mstatus, 8" ::: "memory");  /* MIE */
}

void __ojay_threads_start(SwitchHook hook) {
  interrupts_start();
  switch_hook = hook;
}

void __ojay_set_time_slice(uint32_t ms) {
  __ojay_clock_ms();
  interrupts_start();
  slice_ms = ms;
  timer_slices(ms);
}

/* The frame (32-bit words from the saved stack pointer up): ra, t0-t6,
 * a0-a7, s0-s11, mepc, the context pointer, 2 unused; with an FPU f0-f31
 * (from byte 128) and fcsr after them. */
#define FRAME_MEPC 28
#define FRAME_CTX 29
#if defined(__riscv_flen) && __riscv_flen == 64
#define FRAME_BYTES 400
#define FREG_BYTES 8
#define FSTORE "fsd"
#define FLOAD "fld"
#elif defined(__riscv_flen) && __riscv_flen == 32
#define FRAME_BYTES 272
#define FREG_BYTES 4
#define FSTORE "fsw"
#define FLOAD "flw"
#else
#define FRAME_BYTES 128
#endif

/* The trap that switches threads (an ecall, or the timer's interrupt): the
 * frame is saved, and this gives the stack pointer of the frame to return
 * into. */
void *__ojay_trap_switch(uint32_t *frame) {
  uint32_t cause;
  __asm__ volatile("csrr %0, mcause" : "=r"(cause));
  if (cause & 0x80000000u) {  /* an interrupt */
    if (!timer_interrupt(cause & 0x7FFFFFFFu) || !switch_hook || !slice_ms) return frame;
    if (__ojay_preempt_lock) {
      __ojay_preempt_pending = 1;
      return frame;
    }
  } else {
    frame[FRAME_MEPC] += 4;  /* (after the ecall) */
    if (!switch_hook) return frame;
  }
  frame[FRAME_CTX] = &__ojay_context ? (uint32_t)(uintptr_t)__ojay_context : 0;
  void *limit = 0;
  uint32_t *next = (uint32_t *)switch_hook(frame, &limit);
  if (&__ojay_context) __ojay_context = (void *)(uintptr_t)next[FRAME_CTX];
  return next;
}

#define TRAP_STR2(x) #x
#define TRAP_STR(x) TRAP_STR2(x)
#define TRAP_X(op)                                                                                              \
  "  " #op " ra, 0(sp)\n  " #op " t0, 4(sp)\n  " #op " t1, 8(sp)\n  " #op " t2, 12(sp)\n  " #op " t3, 16(sp)\n" \
  "  " #op " t4, 20(sp)\n  " #op " t5, 24(sp)\n  " #op " t6, 28(sp)\n  " #op " a0, 32(sp)\n  " #op " a1, 36(sp)\n" \
  "  " #op " a2, 40(sp)\n  " #op " a3, 44(sp)\n  " #op " a4, 48(sp)\n  " #op " a5, 52(sp)\n  " #op " a6, 56(sp)\n" \
  "  " #op " a7, 60(sp)\n  " #op " s0, 64(sp)\n  " #op " s1, 68(sp)\n  " #op " s2, 72(sp)\n  " #op " s3, 76(sp)\n" \
  "  " #op " s4, 80(sp)\n  " #op " s5, 84(sp)\n  " #op " s6, 88(sp)\n  " #op " s7, 92(sp)\n  " #op " s8, 96(sp)\n" \
  "  " #op " s9, 100(sp)\n  " #op " s10, 104(sp)\n  " #op " s11, 108(sp)\n"
#if defined(__riscv_flen)
#define F1(op, n) "  " op " f" #n ", " TRAP_STR(128 + n * FREG_BYTES) "(sp)\n"
#define TRAP_F(op)                                                                                        \
  F1(op, 0) F1(op, 1) F1(op, 2) F1(op, 3) F1(op, 4) F1(op, 5) F1(op, 6) F1(op, 7) F1(op, 8) F1(op, 9)     \
  F1(op, 10) F1(op, 11) F1(op, 12) F1(op, 13) F1(op, 14) F1(op, 15) F1(op, 16) F1(op, 17) F1(op, 18)     \
  F1(op, 19) F1(op, 20) F1(op, 21) F1(op, 22) F1(op, 23) F1(op, 24) F1(op, 25) F1(op, 26) F1(op, 27)     \
  F1(op, 28) F1(op, 29) F1(op, 30) F1(op, 31)
#define FCSR_OFFSET TRAP_STR(128 + 32 * FREG_BYTES)
#define TRAP_SAVE_F TRAP_F(FSTORE) "  csrr t0, fcsr\n  sw t0, " FCSR_OFFSET "(sp)\n"
#define TRAP_LOAD_F TRAP_F(FLOAD) "  lw t0, " FCSR_OFFSET "(sp)\n  csrw fcsr, t0\n"
#else
#define TRAP_SAVE_F ""
#define TRAP_LOAD_F ""
#endif
__asm__(
    ".section .text.__ojay_switch_trap, \"ax\", @progbits\n"
    ".global __ojay_switch_trap\n"
    "__ojay_switch_trap:\n"
    "  addi sp, sp, -" TRAP_STR(FRAME_BYTES) "\n"
    TRAP_X(sw)
    TRAP_SAVE_F
    "  csrr t0, mepc\n"
    "  sw t0, 112(sp)\n"
    "  mv a0, sp\n"
    "  call __ojay_trap_switch\n"
    "  mv sp, a0\n"
    "  lw t0, 112(sp)\n"
    "  csrw mepc, t0\n"
    "  li t0, 0x1880\n"               /* mret: to machine mode, interrupts on (MPP = M, MPIE) */
    "  csrs mstatus, t0\n"
    TRAP_LOAD_F
    TRAP_X(lw)
    "  addi sp, sp, " TRAP_STR(FRAME_BYTES) "\n"
    "  mret\n");

void *__ojay_task_stack_init(void *stack_top, void (*entry)(void *), void *arg) {
  enum { WORDS = FRAME_BYTES / 4 };
  uint32_t *sp = (uint32_t *)((uintptr_t)stack_top & ~(uintptr_t)15);
  sp -= WORDS;
  for (int i = 0; i < WORDS; ++i) sp[i] = 0;
  sp[0] = (uint32_t)(uintptr_t)__ojay_task_returned; /* ra */
  sp[8] = (uint32_t)(uintptr_t)arg;                  /* a0 */
  sp[FRAME_MEPC] = (uint32_t)(uintptr_t)entry;
  return sp;
}
#endif
#endif
