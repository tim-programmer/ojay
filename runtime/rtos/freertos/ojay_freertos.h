/*
 * ojay under FreeRTOS: include this at the end of FreeRTOSConfig.h.
 *
 * Jai code finds its context (allocator, logger, temporary storage, ...)
 * through one pointer, __ojay_context. Under FreeRTOS every task has its own:
 * the task-switch trace hooks below save it in the task that is switched out
 * (in one of its thread-local storage pointers) and load it for the task that
 * is switched in (a task that has none yet gets the default context). So
 * FreeRTOSConfig.h needs
 *
 *   #define configNUM_THREAD_LOCAL_STORAGE_POINTERS 1   (or more)
 *
 * and must not define traceTASK_SWITCHED_IN / traceTASK_SWITCHED_OUT itself
 * (to trace switches too, define OJAY_FREERTOS_TRACE_SWITCHED_IN() and
 * OJAY_FREERTOS_TRACE_SWITCHED_OUT(), which the hooks call as well).
 * OJAY_FREERTOS_TLS_INDEX (default 0) chooses the pointer.
 *
 * The rest of the integration is ojay_freertos.c (compile it with the
 * application, it needs configSUPPORT_DYNAMIC_ALLOCATION,
 * configUSE_MUTEXES, configUSE_COUNTING_SEMAPHORES,
 * INCLUDE_xTaskGetSchedulerState, INCLUDE_uxTaskPriorityGet and
 * INCLUDE_vTaskDelete) and the runtime library
 * libojayrt_arm32_freertos.a; compile the Jai code with ojay-arm32
 * --os freertos.
 */
#ifndef OJAY_FREERTOS_H
#define OJAY_FREERTOS_H

#ifndef OJAY_FREERTOS_TLS_INDEX
#define OJAY_FREERTOS_TLS_INDEX 0
#endif

#ifndef OJAY_FREERTOS_TRACE_SWITCHED_IN
#define OJAY_FREERTOS_TRACE_SWITCHED_IN()
#endif
#ifndef OJAY_FREERTOS_TRACE_SWITCHED_OUT
#define OJAY_FREERTOS_TRACE_SWITCHED_OUT()
#endif

#if !defined(__ASSEMBLER__) && !defined(__IAR_SYSTEMS_ASM__)
void __ojay_freertos_task_switched_out(void);
void __ojay_freertos_task_switched_in(void);
#endif

#define traceTASK_SWITCHED_OUT()            \
  do {                                      \
    OJAY_FREERTOS_TRACE_SWITCHED_OUT();     \
    __ojay_freertos_task_switched_out();    \
  } while (0)
#define traceTASK_SWITCHED_IN()             \
  do {                                      \
    __ojay_freertos_task_switched_in();     \
    OJAY_FREERTOS_TRACE_SWITCHED_IN();      \
  } while (0)

#endif
