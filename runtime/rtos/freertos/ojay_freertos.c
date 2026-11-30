/*
 * ojay under FreeRTOS: the glue between the ojay runtime
 * (libojayrt_arm32_freertos.a) and FreeRTOS. Compile it with the
 * application, with FreeRTOSConfig.h including ojay_freertos.h.
 *
 *   heap        pvPortMalloc / vPortFree
 *   lock        vTaskSuspendAll / xTaskResumeAll (the runtime's heap
 *               bookkeeping and whole lines of output)
 *   clock       the tick count, in milliseconds
 *   Thread      the Jai Thread module: a thread is a task (at the priority
 *               of the task that starts it), Mutex a FreeRTOS mutex,
 *               Semaphore a counting semaphore
 *   context     the task-switch hooks (see ojay_freertos.h)
 *
 * The console is the runtime's own: the UART the board's linker script
 * selects (the FRDM-MCXN947's LPUART4: the application's vector table must
 * send LP_FLEXCOMM4's interrupt, IRQ 39, to __ojay_mcx_uart_irq for console
 * input), or the program's __ojay_console_write.
 */
#include <stddef.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "../ojay_rtos.h"

#ifndef OJAY_FREERTOS_H
#error "FreeRTOSConfig.h must #include \"ojay_freertos.h\" (at its end)"
#endif
#if configNUM_THREAD_LOCAL_STORAGE_POINTERS <= OJAY_FREERTOS_TLS_INDEX
#error "ojay needs a thread-local storage pointer: configNUM_THREAD_LOCAL_STORAGE_POINTERS > OJAY_FREERTOS_TLS_INDEX"
#endif
#if !configSUPPORT_DYNAMIC_ALLOCATION || !configUSE_MUTEXES || !configUSE_COUNTING_SEMAPHORES
#error "ojay needs configSUPPORT_DYNAMIC_ALLOCATION, configUSE_MUTEXES and configUSE_COUNTING_SEMAPHORES"
#endif
#if !(INCLUDE_xTaskGetSchedulerState || configUSE_TIMERS) || !INCLUDE_uxTaskPriorityGet || !INCLUDE_vTaskDelete
#error "ojay needs INCLUDE_xTaskGetSchedulerState, INCLUDE_uxTaskPriorityGet and INCLUDE_vTaskDelete"
#endif

static int in_interrupt(void) {
  uint32_t ipsr;
  __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
  return ipsr != 0;
}

static int scheduler_running(void) { return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED; }

static TickType_t ticks(int32_t ms) {
  if (ms < 0) return portMAX_DELAY;
  return pdMS_TO_TICKS((uint32_t)ms);
}

/* ---------------------------------------------------------------- heap, lock, clock */

void *__ojay_rtos_malloc(size_t n) { return pvPortMalloc(n); }
void __ojay_rtos_free(void *p) { vPortFree(p); }

/* Before the scheduler starts there is only main; in an interrupt the
 * scheduler cannot be suspended (nor does it switch tasks). */
void __ojay_rtos_lock(void) {
  if (scheduler_running() && !in_interrupt()) vTaskSuspendAll();
}
void __ojay_rtos_unlock(void) {
  if (scheduler_running() && !in_interrupt()) (void)xTaskResumeAll();
}

uint64_t __ojay_rtos_clock_ms(void) {
  /* The tick count wraps around; count the wraps (it is read far more often). */
  static uint32_t last, wraps;
  uint32_t primask;
  __asm volatile("mrs %0, primask\n cpsid i" : "=r"(primask)::"memory");
  uint32_t now = (uint32_t)(in_interrupt() ? xTaskGetTickCountFromISR() : xTaskGetTickCount());
  if (now < last) wraps++;
  last = now;
  uint64_t t = (uint64_t)wraps << 32 | now;
  __asm volatile("msr primask, %0" ::"r"(primask) : "memory");
  return t * 1000u / configTICK_RATE_HZ;
}

void __ojay_rtos_sleep_ms(uint32_t ms) {
  if (!scheduler_running() || in_interrupt()) return;
  if (ms == 0) {
    taskYIELD();
  } else {
    TickType_t t = pdMS_TO_TICKS(ms);
    vTaskDelay(t ? t : 1);
  }
}

/* ---------------------------------------------------------------- the Thread module */

typedef struct {
  void (*entry)(void *);
  void *arg;
  TaskHandle_t task;
  SemaphoreHandle_t done; /* given when entry has returned */
} OjayTask;

static void task_main(void *p) {
  OjayTask *t = (OjayTask *)p;
  t->entry(t->arg);
  xSemaphoreGive(t->done);
  vTaskDelete(NULL);
}

void *__ojay_rtos_thread_start(void (*entry)(void *), void *arg, int32_t stack_size) {
  OjayTask *t = (OjayTask *)pvPortMalloc(sizeof *t);
  if (!t) return NULL;
  t->entry = entry;
  t->arg = arg;
  t->task = NULL;
  t->done = xSemaphoreCreateBinary();
  UBaseType_t priority = scheduler_running() ? uxTaskPriorityGet(NULL) : tskIDLE_PRIORITY + 1;
  uint32_t depth = ((uint32_t)stack_size + sizeof(StackType_t) - 1) / sizeof(StackType_t);
  if (!t->done || xTaskCreate(task_main, "jai", (configSTACK_DEPTH_TYPE)depth, t, priority, &t->task) != pdPASS) {
    if (t->done) vSemaphoreDelete(t->done);
    vPortFree(t);
    return NULL;
  }
  return t;
}

int32_t __ojay_rtos_thread_join(void *p, int32_t ms) {
  OjayTask *t = (OjayTask *)p;
  if (xSemaphoreTake(t->done, ticks(ms)) != pdTRUE) return 0;
  xSemaphoreGive(t->done); /* (asking again gets the same answer) */
  return 1;
}

/* After a successful join (the task has deleted itself). */
void __ojay_rtos_thread_free(void *p) {
  OjayTask *t = (OjayTask *)p;
  vSemaphoreDelete(t->done);
  vPortFree(t);
}

/* FreeRTOS slices time between tasks of the same priority at every tick when
 * configUSE_TIME_SLICING is on (the default): nothing to change at run time. */
void __ojay_rtos_set_time_slice(uint32_t ms) { (void)ms; }

void *__ojay_rtos_mutex_create(void) { return xSemaphoreCreateMutex(); }
void __ojay_rtos_mutex_destroy(void *m) { vSemaphoreDelete((SemaphoreHandle_t)m); }
void __ojay_rtos_mutex_lock(void *m) { xSemaphoreTake((SemaphoreHandle_t)m, portMAX_DELAY); }
void __ojay_rtos_mutex_unlock(void *m) { xSemaphoreGive((SemaphoreHandle_t)m); }

void *__ojay_rtos_semaphore_create(int32_t initial) {
  return xSemaphoreCreateCounting(0x7FFFFFFF, initial > 0 ? (UBaseType_t)initial : 0);
}
void __ojay_rtos_semaphore_destroy(void *s) { vSemaphoreDelete((SemaphoreHandle_t)s); }
/* (Interrupt handlers may signal.) */
void __ojay_rtos_semaphore_signal(void *s, int32_t count) {
  if (in_interrupt()) {
    BaseType_t woken = pdFALSE;
    for (int32_t i = 0; i < count; ++i) xSemaphoreGiveFromISR((SemaphoreHandle_t)s, &woken);
    portYIELD_FROM_ISR(woken);
  } else {
    for (int32_t i = 0; i < count; ++i) xSemaphoreGive((SemaphoreHandle_t)s);
  }
}
int32_t __ojay_rtos_semaphore_wait(void *s, int32_t ms) {
  return xSemaphoreTake((SemaphoreHandle_t)s, ticks(ms)) == pdTRUE;
}

/* ---------------------------------------------------------------- the context per task */

/* Defined by a Jai program that uses the context (compiled with --os freertos). */
extern void *__ojay_context __attribute__((weak));
extern char __ojay_default_context[] __attribute__((weak));

void __ojay_freertos_task_switched_out(void) {
  if (&__ojay_context) vTaskSetThreadLocalStoragePointer(NULL, OJAY_FREERTOS_TLS_INDEX, __ojay_context);
}

void __ojay_freertos_task_switched_in(void) {
  if (&__ojay_context) {
    void *c = pvTaskGetThreadLocalStoragePointer(NULL, OJAY_FREERTOS_TLS_INDEX);
    __ojay_context = c ? c : (void *)__ojay_default_context;
  }
}
