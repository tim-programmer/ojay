/* FreeRTOS on the FRDM-MCXN947 (Cortex-M33 core 0, secure, no TrustZone
 * partitioning: the ARM_CM33_NTZ port), with Jai code compiled by ojay. */
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#define configCPU_CLOCK_HZ                         48000000  /* FRO 48 MHz, as after reset */
#define configTICK_RATE_HZ                         1000      /* (app.jai: ticks are ms) */
#define configUSE_PREEMPTION                       1
#define configUSE_TIME_SLICING                     1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION    0
#define configUSE_TICKLESS_IDLE                    0
#define configMAX_PRIORITIES                       5
#define configMINIMAL_STACK_SIZE                   256
#define configMAX_TASK_NAME_LEN                    12
#define configTICK_TYPE_WIDTH_IN_BITS              TICK_TYPE_WIDTH_32_BITS
#define configSTACK_DEPTH_TYPE                     uint32_t  /* (app.jai declares xTaskCreate so) */
#define configIDLE_SHOULD_YIELD                    1
#define configUSE_TASK_NOTIFICATIONS               1
#define configUSE_MUTEXES                          1         /* the Thread module's Mutex */
#define configUSE_RECURSIVE_MUTEXES                0
#define configUSE_COUNTING_SEMAPHORES              1         /* its Semaphore */
#define configQUEUE_REGISTRY_SIZE                  0
#define configUSE_QUEUE_SETS                       0
#define configENABLE_BACKWARD_COMPATIBILITY        0

/* Memory: everything from the FreeRTOS heap (heap_4), the ojay runtime's
 * default allocator included. */
#define configSUPPORT_STATIC_ALLOCATION            0
#define configSUPPORT_DYNAMIC_ALLOCATION           1
#define configTOTAL_HEAP_SIZE                      (96 * 1024)
#define configAPPLICATION_ALLOCATED_HEAP           0

#define configUSE_IDLE_HOOK                        0
#define configUSE_TICK_HOOK                        0
#define configCHECK_FOR_STACK_OVERFLOW             2
#define configUSE_MALLOC_FAILED_HOOK               1
#define configUSE_TIMERS                           0
#define configUSE_CO_ROUTINES                      0

/* The Cortex-M33 port: the core runs secure, with no TrustZone split, an
 * FPU and no MPU. */
#define configENABLE_TRUSTZONE                     0
#define configRUN_FREERTOS_SECURE_ONLY             1
#define configENABLE_FPU                           1
#define configENABLE_MPU                           0
#define configENABLE_MVE                           0

/* Interrupt priorities: the MCX N947 has 3 priority bits. */
#define configPRIO_BITS                                  3
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY          7
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY     2
#define configKERNEL_INTERRUPT_PRIORITY      (configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define configMAX_SYSCALL_INTERRUPT_PRIORITY (configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))

#define INCLUDE_vTaskPrioritySet                   0
#define INCLUDE_uxTaskPriorityGet                  1   /* (the glue: new threads get their creator's priority) */
#define INCLUDE_vTaskDelete                        1   /* (a thread's task deletes itself when done) */
#define INCLUDE_vTaskSuspend                       1
#define INCLUDE_vTaskDelayUntil                    1
#define INCLUDE_vTaskDelay                         1
#define INCLUDE_xTaskGetSchedulerState             1   /* (the glue) */
#define INCLUDE_xTaskGetCurrentTaskHandle          1

/* Assertions stop the program with a message on the console. */
#if !defined(__ASSEMBLER__)
void app_assert_failed(const char *file, int line);
#endif
#define configASSERT(x) if (!(x)) app_assert_failed(__FILE__, __LINE__)

/* ojay: each task has its own Jai context, kept in this thread-local
 * storage pointer by the task-switch hooks that ojay_freertos.h defines. */
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS    1
#define OJAY_FREERTOS_TLS_INDEX                    0
#include "ojay_freertos.h"

#endif
