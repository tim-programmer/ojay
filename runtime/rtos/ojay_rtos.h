/*
 * The ojay RTOS glue: what an RTOS's glue file (freertos/ojay_freertos.c,
 * zephyr/ojay_zephyr.c) provides to the ojay runtime (libojayrt_arm32_freertos.a,
 * libojayrt_arm32_zephyr.a) and to the Jai Thread module, which call these.
 * The runtime is built without the RTOS's headers; the glue is compiled in the
 * application's build, with them. A port to another RTOS implements these.
 *
 * tools/check_c_abi.py checks the Thread module's declarations against this.
 */
#ifndef OJAY_RTOS_H
#define OJAY_RTOS_H

#include <stddef.h>
#include <stdint.h>

/* ---- the runtime's needs */

void *__ojay_rtos_malloc(size_t n);     /* the RTOS heap (thread-safe; null when out of memory) */
void __ojay_rtos_free(void *p);
void __ojay_rtos_lock(void);            /* keeps the other tasks out (nests; nothing in an interrupt) */
void __ojay_rtos_unlock(void);
uint64_t __ojay_rtos_clock_ms(void);    /* milliseconds since the RTOS started */
void __ojay_rtos_sleep_ms(uint32_t ms); /* 0: yield (nothing in an interrupt) */

/* The console, where the runtime has no UART driver of its own (Zephyr). */
void __ojay_rtos_console_putc(uint8_t c);
int __ojay_rtos_console_getc(void);     /* -1: nothing has arrived */

/* ---- the Thread module's */

/* A task running entry(arg), at the priority of the calling task, with a
 * stack of stack_size bytes; null when it cannot be made. */
void *__ojay_rtos_thread_start(void (*entry)(void *), void *arg, int32_t stack_size);
/* Whether entry has returned, waiting up to ms (-1: as long as it takes). */
int32_t __ojay_rtos_thread_join(void *task, int32_t ms);
void __ojay_rtos_thread_free(void *task);  /* after a successful join */
void __ojay_rtos_set_time_slice(uint32_t ms);

void *__ojay_rtos_mutex_create(void);
void __ojay_rtos_mutex_destroy(void *m);
void __ojay_rtos_mutex_lock(void *m);
void __ojay_rtos_mutex_unlock(void *m);

void *__ojay_rtos_semaphore_create(int32_t initial);
void __ojay_rtos_semaphore_destroy(void *s);
void __ojay_rtos_semaphore_signal(void *s, int32_t count);  /* (interrupt handlers too) */
int32_t __ojay_rtos_semaphore_wait(void *s, int32_t ms);    /* whether it was signaled (-1: no timeout) */

#endif
