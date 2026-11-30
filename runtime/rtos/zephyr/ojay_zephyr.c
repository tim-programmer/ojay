/*
 * ojay under Zephyr: the glue between the ojay runtime
 * (libojayrt_arm32_zephyr.a) and Zephyr, built by the ojay Zephyr module
 * (CONFIG_OJAY).
 *
 *   heap        k_malloc / k_free (the system heap; the module adds
 *               CONFIG_OJAY_HEAP_SIZE to it)
 *   lock        k_sched_lock / k_sched_unlock
 *   clock       k_uptime_get
 *   console     the zephyr,console UART, polled (print, write_string; the
 *               Console module's input)
 *   Thread      the Jai Thread module: a thread is a Zephyr thread (at the
 *               priority of the one that starts it, its stack from
 *               k_thread_stack_alloc), Mutex a k_mutex, Semaphore a k_sem
 *
 * The context pointer is thread-local (CONFIG_THREAD_LOCAL_STORAGE), so
 * nothing is needed for it here.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>

#include "../ojay_rtos.h"

#if !defined(CONFIG_THREAD_LOCAL_STORAGE)
#error "ojay needs CONFIG_THREAD_LOCAL_STORAGE (the Jai context is thread-local)"
#endif
#if !defined(CONFIG_FP_HARDABI)
#error "ojay-arm32 objects use the hard-float ABI: set CONFIG_FPU=y and CONFIG_FP_HARDABI=y"
#endif

/* ---------------------------------------------------------------- heap, lock, clock */

void *__ojay_rtos_malloc(size_t n) { return k_malloc(n); }
void __ojay_rtos_free(void *p) { k_free(p); }

void __ojay_rtos_lock(void) {
  if (!k_is_in_isr()) k_sched_lock();
}
void __ojay_rtos_unlock(void) {
  if (!k_is_in_isr()) k_sched_unlock();
}

uint64_t __ojay_rtos_clock_ms(void) { return (uint64_t)k_uptime_get(); }

void __ojay_rtos_sleep_ms(uint32_t ms) {
  if (k_is_in_isr()) return;
  if (ms == 0) k_yield();
  else k_msleep((int32_t)ms);
}

/* ---------------------------------------------------------------- console */

#if DT_HAS_CHOSEN(zephyr_console)
static const struct device *const console = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
#else
static const struct device *const console = NULL;
#endif

void __ojay_rtos_console_putc(uint8_t c) {
  if (console && device_is_ready(console)) uart_poll_out(console, c);
}

int __ojay_rtos_console_getc(void) {
  unsigned char c;
  if (!console || !device_is_ready(console) || uart_poll_in(console, &c) != 0) return -1;
  return c;
}

/* ---------------------------------------------------------------- the Thread module */

typedef struct {
  struct k_thread thread;
  k_thread_stack_t *stack;
  void (*entry)(void *);
  void *arg;
} OjayTask;

static void task_main(void *p, void *unused1, void *unused2) {
  ARG_UNUSED(unused1);
  ARG_UNUSED(unused2);
  OjayTask *t = (OjayTask *)p;
  t->entry(t->arg);
}

void *__ojay_rtos_thread_start(void (*entry)(void *), void *arg, int32_t stack_size) {
  OjayTask *t = (OjayTask *)k_malloc(sizeof *t);
  if (!t) return NULL;
  memset(t, 0, sizeof *t);
  t->stack = k_thread_stack_alloc((size_t)stack_size, 0);
  if (!t->stack) {
    k_free(t);
    return NULL;
  }
  t->entry = entry;
  t->arg = arg;
  k_thread_create(&t->thread, t->stack, (size_t)stack_size, task_main, t, NULL, NULL,
                  k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
  k_thread_name_set(&t->thread, "jai");
  return t;
}

int32_t __ojay_rtos_thread_join(void *p, int32_t ms) {
  OjayTask *t = (OjayTask *)p;
  return k_thread_join(&t->thread, ms < 0 ? K_FOREVER : K_MSEC(ms)) == 0;
}

/* After a successful join. */
void __ojay_rtos_thread_free(void *p) {
  OjayTask *t = (OjayTask *)p;
  k_thread_stack_free(t->stack);
  k_free(t);
}

void __ojay_rtos_set_time_slice(uint32_t ms) {
#if defined(CONFIG_TIMESLICING)
  k_sched_time_slice_set((int32_t)ms, 0); /* (every preemptible thread) */
#else
  ARG_UNUSED(ms);
#endif
}

void *__ojay_rtos_mutex_create(void) {
  struct k_mutex *m = (struct k_mutex *)k_malloc(sizeof *m);
  if (m) k_mutex_init(m);
  return m;
}
void __ojay_rtos_mutex_destroy(void *m) { k_free(m); }
void __ojay_rtos_mutex_lock(void *m) { k_mutex_lock((struct k_mutex *)m, K_FOREVER); }
void __ojay_rtos_mutex_unlock(void *m) { k_mutex_unlock((struct k_mutex *)m); }

void *__ojay_rtos_semaphore_create(int32_t initial) {
  struct k_sem *s = (struct k_sem *)k_malloc(sizeof *s);
  if (s) k_sem_init(s, initial > 0 ? (unsigned int)initial : 0, K_SEM_MAX_LIMIT);
  return s;
}
void __ojay_rtos_semaphore_destroy(void *s) { k_free(s); }
void __ojay_rtos_semaphore_signal(void *s, int32_t count) {
  for (int32_t i = 0; i < count; ++i) k_sem_give((struct k_sem *)s);  /* (also in interrupts) */
}
int32_t __ojay_rtos_semaphore_wait(void *s, int32_t ms) {
  return k_sem_take((struct k_sem *)s, ms < 0 ? K_FOREVER : K_MSEC(ms)) == 0;
}
